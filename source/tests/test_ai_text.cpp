// AI に渡す文(「AI 用にコピー」)の検査。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// ・保存した記録を読み戻すと、記録した直後と同じ文になるか(続きのファイルがある時・1件ごとに分けて保存した時も)
// ・途中で終わった記録からも作れるか
// ・保存先の中から、一番新しい1回の記録を選ぶか
// ・一覧の件数が、「記録の概要」の数と合うか(記録の途中で対象を変更した時・リセットした時も)
// ・カクつきがとても多い時や、PC の情報が長い時も、決めた文字数に収まり、影響の大きい物が残るか
// ・1件も無い時は、何も作らないか
// ・記録中の控えが、2つのスレッドから同時に使っても合うか。停止・リセット・「消去」の後も正しいか
// ・ファイルの場所が入らないか
//
// 本物の記録で確かめる時: test_ai_text --read <記録のフォルダ> <文を書くファイル> [言語]
//   記録は読むだけ。フォルダに stutto_pc_info.txt があれば、その中身も入れる。

#include "scenario_reports.hpp"
#include "test_common.hpp"
#include "stuttometer/ai_text.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/json_reporter.hpp"
#include "stuttometer/pc_info.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/session_bundle.hpp"
#include "stuttometer/ui_text.hpp"
#include "stuttometer/internal/session_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

namespace fs = std::filesystem;
namespace i18n = stuttometer::i18n;
using namespace stuttometer;

namespace {

constexpr uint32_t GAME_PID = 46768;
constexpr const char* GAME = "PathOfExileSteam.exe";
constexpr uint64_t QPC = 10'000'000;

std::string narrow(std::wstring_view w) { return utf16_to_utf8(std::wstring(w)); }
bool contains(std::wstring_view text, std::wstring_view part) { return text.find(part) != std::wstring_view::npos; }

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string utc_after(double seconds) {
    const auto total = static_cast<long long>(seconds * 1000.0) + (12 * 3600 + 44 * 60 + 2) * 1000LL; // 12:44:02 から
    char text[64]{};
    sprintf_s(text, "2026-12-%02lldT%02lld:%02lld:%02lld.%03lldZ", 29 + total / 86'400'000, total / 3'600'000 % 24, total / 60'000 % 60, total / 1000 % 60, total % 1000);
    return text;
}

// 画面のプログラムが、記録中にしている事と同じ物
struct Recorded {
    SessionBenchmark benchmark{QPC};
    AiRecording recording;
    std::vector<DiagnosticReport> reports;
    double seconds{0.0};

    explicit Recorded(uint32_t pid = GAME_PID) {
        if (pid != 0) benchmark.retarget(pid);
        recording.started_utc = utc_after(0.0);
    }
    void add(DiagnosticReport report) {
        seconds += 7.3;
        report.timestamp_utc = utc_after(seconds);
        report.trigger.trigger_timestamp_qpc = static_cast<uint64_t>(seconds * QPC);
        benchmark.ingest_report(report);
        recording.add(report);
        reports.push_back(std::move(report));
    }
    void stop() {
        benchmark.freeze_duration();
        recording.summary = benchmark.get_summary();
    }
};

DiagnosticReport of_game(DiagnosticReport report) {
    report.trigger.target_pid = GAME_PID;
    report.target_process = GAME;
    return report;
}

nlohmann::json header_config(const char* target) {
    return { { "target_process", target }, { "output_dir", "C:\\Users\\Yamada\\Documents\\Stuttometer" } }; // 前の Version の記録には、保存先が入っている
}

bool save(const Recorded& recorded, const fs::path& file, const char* target, uint64_t max_bytes, bool with_summary) {
    SessionBundleWriter writer;
    writer.set_max_file_bytes(max_bytes);
    if (!writer.open(file, header_config(target), false, 1000, true)) return false;
    for (const auto& report : recorded.reports) if (!writer.write_report(report)) return false;
    if (with_summary && !writer.write_summary(*recorded.recording.summary)) return false;
    writer.close();
    return true;
}

size_t files_in(const fs::path& dir) { return static_cast<size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator())); }

const std::wstring PC_INFO = [] {
    std::wstring text = L"[題]\n[説明]\n\nCPU: AMD Ryzen 5 7600\nGPU: AMD Radeon RX 7800 XT\n";
    return text;
}();

void check_no_place(const std::wstring& text) {
    for (const wchar_t* part : { L"Yamada", L"C:\\", L"\\Users\\", L"\\Device\\", L"[?]" }) STUTTO_ASSERT_MSG(!contains(text, part), narrow(part));
}

// 最初に違う行を見せる
void check_same(const std::wstring& a, const std::wstring& b) {
    if (a == b) return;
    const auto [x, y] = std::ranges::mismatch(a, b);
    const auto line = [](const std::wstring& s, size_t at) {
        const size_t from = s.rfind(L'\n', at ? at - 1 : 0) + 1;
        return narrow(s.substr(from, s.find(L'\n', at) - from));
    };
    const size_t at = static_cast<size_t>(x - a.begin());
    STUTTO_ASSERT_MSG(a == b, line(a, at) + "\n  <-> " + line(b, at));
}

// 「## カクつき(243件)」。全部を並べられなかった時は、並べた件数を返す
size_t listed(const std::wstring& text, const char* title, uint64_t total) {
    const std::wstring all = L"## " + trf("ai.list_all", { { "title", tr(title) }, { "count", total } }) + L"\n";
    if (total == 0) {
        STUTTO_ASSERT_MSG(!contains(text, std::wstring(L"## ") + tr(title) + L"("), title);
        return 0;
    }
    if (contains(text, all)) return total;
    for (uint64_t count = 1; count < total; ++count) {
        if (contains(text, L"## " + trf("ai.list_part", { { "title", tr(title) }, { "count", count }, { "total", total } }) + L"\n")) return count;
    }
    STUTTO_ASSERT_MSG(false, std::string("no list: ") + title + " " + std::to_string(total) + "\n" + narrow(text.substr(0, 6000)));
    return 0;
}

void check_counts(const std::wstring& text, const BenchmarkSummary& s) {
    listed(text, "ai.list_stutters", s.stutters_detected - s.judder_episodes);
    listed(text, "copy.judder", s.judder_episodes);
    listed(text, "copy.audio", s.audio_glitches_detected);
    listed(text, "ai.list_network", s.network ? s.network->recorded() : 0);
}

NetworkSummary measured() {
    NetworkSummary n;
    n.status = NetworkStatus::Measured;
    n.usual_ms = 58.2;
    n.max_ms = 850.0;
    n.stopped_max_ms = 264.7;
    n.responses = 72000;
    n.resent_packets = 42;
    n.threshold_ms = 150.0;
    n.router_usual_ms = 0.8;
    n.router_max_ms = 412.6;
    n.router_replies = 3600;
    n.router_no_replies = 12;
    return n;
}

// 保存したファイルを読み戻すと、記録した直後と同じ文になるか
void test_files() {
    std::cout << "[TEST] the text made from saved files is the same as the text made while recording\n";
    const auto& scenarios = test::scenario_reports();
    size_t texts = 0, split = 0;
    for (const bool all_apps : { false, true }) {
        for (size_t from = 0; from < scenarios.size(); from += 25) {
            Recorded recorded(all_apps ? 0 : GAME_PID);
            for (size_t i = from; i < (std::min)(from + 25, scenarios.size()); ++i) recorded.add(all_apps ? scenarios[i] : of_game(scenarios[i]));
            NetworkSummary network = measured();
            if (all_apps) network = NetworkSummary{ .status = NetworkStatus::AllApps };
            recorded.benchmark.set_network(network, recorded.benchmark.network_generation());
            recorded.stop();
            for (const uint64_t max_bytes : { uint64_t{ 0 }, uint64_t{ 60'000 } }) {
                const fs::path dir = fresh_dir("stutto_ai_files");
                STUTTO_ASSERT(save(recorded, dir / "stutto_session_20261229_200000_1_0.jsonl", all_apps ? "" : GAME, max_bytes, true));
                if (max_bytes != 0) split += files_in(dir) > 1;
                AiReadResult read = read_latest_recording(dir);
                STUTTO_ASSERT(read.status == AiReadResult::Status::Ok && read.recording.summary_was_saved && !read.recording.started_utc.empty());
                read.recording.started_utc = recorded.recording.started_utc; // 見出しには、書いた時刻が入る
                for (const char* language : { "ja", "en" }) {
                    STUTTO_ASSERT(i18n::set_language(language));
                    const std::wstring text = make_ai_text(recorded.recording, PC_INFO);
                    check_same(make_ai_text(read.recording, PC_INFO), text);
                    if (text.empty()) continue;
                    ++texts;
                    check_no_place(text);
                    check_counts(text, *recorded.recording.summary);
                    STUTTO_ASSERT(contains(text, utf8_to_utf16(recorded.recording.summary->to_markdown()))); // 「記録の概要」のコピーと同じ物
                    STUTTO_ASSERT(contains(text, L"AMD Ryzen 5 7600"));
                    STUTTO_ASSERT(pasted_length(text) <= AI_TEXT_MAX_CHARS);
                }
                fs::remove_all(dir);
            }
        }
    }
    std::cout << "  texts " << texts << ", recordings in several files " << split << "\n";
    STUTTO_ASSERT(texts > 20 && split > 2);
}

// 最後のまとめの行が無い記録(アプリや PC が落ちた時)と、1件ごとに分けて保存した記録
void test_without_summary() {
    std::cout << "[TEST] recordings without the last line\n";
    STUTTO_ASSERT(i18n::set_language("ja"));
    Recorded recorded;
    for (const auto& r : test::scenario_reports()) recorded.add(of_game(r));
    recorded.stop();
    BenchmarkSummary& summary = *recorded.recording.summary;
    summary.duration_ms = recorded.seconds * 1000.0; // 最後の1件までの時間

    const fs::path dir = fresh_dir("stutto_ai_unfinished");
    const fs::path file = dir / "stutto_session_20261229_200000_1_0.jsonl";
    STUTTO_ASSERT(save(recorded, file, GAME, 0, false));
    { std::ofstream(file, std::ios::app | std::ios::binary) << R"({"report":{"timestamp_utc":"2026-12-29T)"; } // 書いている途中で終わった行
    AiReadResult read = read_latest_recording(dir);
    STUTTO_ASSERT(read.status == AiReadResult::Status::Ok && !read.recording.summary_was_saved);
    STUTTO_ASSERT(read.recording.summary && read.recording.summary->target_pid == GAME_PID && read.recording.summary->target_process == GAME);
    recorded.recording.summary_was_saved = false;
    summary.network.reset(); // 測った値は、まとめの行にしか無い
    read.recording.started_utc = recorded.recording.started_utc;
    read.recording.summary->duration_ms = summary.duration_ms; // 見出しの時刻は、今の時刻
    const std::wstring text = make_ai_text(read.recording, PC_INFO);
    check_same(text, make_ai_text(recorded.recording, PC_INFO));
    STUTTO_ASSERT(contains(text, tr("ai.no_summary")) && !contains(text, tr("copy.pacing")) && !contains(text, tr("copy.frames")));
    fs::remove_all(dir);

    // 記録時間は、始まりから最後の1件まで
    {
        const fs::path d = fresh_dir("stutto_ai_duration");
        std::ofstream out(d / "stutto_session_20261229_200000_1_0.jsonl", std::ios::binary);
        out << nlohmann::json{ { "type", "header" }, { "started_utc", utc_after(0.0) }, { "config_snapshot", header_config(GAME) } }.dump() << "\n";
        for (const auto& r : recorded.reports) out << nlohmann::json{ { "type", "report" }, { "report", JsonReporter{}.to_json(r) } }.dump() << "\n";
        out.close();
        const AiReadResult r = read_latest_recording(d);
        STUTTO_ASSERT(r.status == AiReadResult::Status::Ok && std::abs(r.recording.summary->duration_ms - summary.duration_ms) < 2.0);
        fs::remove_all(d);
    }

    // 1件ごとに分けて保存した記録。前の回の物と、消えた古い物がある時
    const fs::path each = fresh_dir("stutto_ai_each");
    JsonReporter reporter;
    const auto write = [&](const DiagnosticReport& r, uint32_t index, size_t keep) {
        session_helpers::save_per_trigger_reports(r, each, index, 1000 + index, false, reporter, "", nullptr, keep);
        Sleep(2); // 書いた時刻で並べるので、同じ時刻にしない
    };
    const size_t count = (std::min)(recorded.reports.size(), size_t{ 60 });
    for (uint32_t i = 0; i < 5; ++i) write(recorded.reports[i], i, 1000);
    for (uint32_t i = 0; i < count; ++i) write(recorded.reports[i], i, 1000);
    Recorded same(0);
    for (size_t i = 0; i < count; ++i) same.add(of_game(test::scenario_reports()[i]));
    same.stop();
    const auto compare = [&](uint32_t deleted) {
        AiReadResult r = read_latest_recording(each);
        STUTTO_ASSERT(r.status == AiReadResult::Status::Ok && !r.recording.summary_was_saved && r.recording.started_utc.empty());
        STUTTO_ASSERT_MSG(r.recording.deleted_records == deleted, r.recording.deleted_records);
        STUTTO_ASSERT_MSG(r.recording.records.size() == same.recording.records.size(), r.recording.records.size());
        same.recording.started_utc.clear();
        same.recording.summary_was_saved = false;
        same.recording.deleted_records = deleted;
        same.recording.summary->network.reset();
        same.recording.summary->duration_ms = r.recording.summary->duration_ms;
        check_same(make_ai_text(r.recording, L""), make_ai_text(same.recording, L""));
    };
    compare(0);
    STUTTO_ASSERT(save(recorded, each / "stutto_session_20261228_000000_1_0.jsonl", GAME, 0, true)); // 後から1つのファイルに保存した時は、そちらが新しい
    STUTTO_ASSERT(read_latest_recording(each).recording.summary_was_saved);
    fs::remove_all(each);
}

// 一番新しい1回の記録を選ぶか・読めない時
void test_which_file() {
    std::cout << "[TEST] the latest recording is used\n";
    using Status = AiReadResult::Status;
    STUTTO_ASSERT(i18n::set_language("ja"));
    const fs::path dir = fresh_dir("stutto_ai_latest");
    STUTTO_ASSERT(read_latest_recording(dir).status == Status::NoFile);
    STUTTO_ASSERT(read_latest_recording(dir / "missing").status == Status::NoFile);
    STUTTO_ASSERT(read_latest_recording({}).status == Status::NoFile);

    const auto one = [&](const char* name, double ms, uint64_t max_bytes = 0, size_t times = 1) {
        Recorded recorded;
        for (size_t i = 0; i < times; ++i) {
            DiagnosticReport r = of_game(test::scenario_reports().front());
            r.trigger.source = TriggerSource::DXGI_PRESENT_STUTTER;
            r.trigger.reason = TriggerReason::STATIC_THRESHOLD;
            r.network.reset();
            r.event_context = {};
            r.trigger.duration_ms = ms;
            recorded.add(r);
        }
        recorded.stop();
        STUTTO_ASSERT(save(recorded, dir / name, GAME, max_bytes, true));
    };
    const auto newest = [&] {
        const AiReadResult read = read_latest_recording(dir);
        STUTTO_ASSERT(read.status == Status::Ok);
        return read.recording.records.front().ms;
    };
    one("stutto_session_20261229_200000_1_0.jsonl", 301.0);
    one("stutto_session_20261229_150000_1_0.jsonl", 302.0); // 書いた時刻より、名前の日時が先
    STUTTO_ASSERT(newest() == 301.0);
    one("test_stutto_session_20261230_000000_1_0.jsonl", 303.0); // 利用者が名前を変えて残した物は使わない
    STUTTO_ASSERT(newest() == 301.0);
    one("stutto_session_20261229_200000_1_1.jsonl", 304.0); // 同じ秒に始めた物は、後で書いた方
    STUTTO_ASSERT(newest() == 304.0);
    one("stutto_session_20261230_000000_1_0.jsonl", 305.0, 20'000, 30); // 続きのファイル
    const AiReadResult parts = read_latest_recording(dir);
    STUTTO_ASSERT(parts.recording.records.size() == 30 && parts.recording.records.front().ms == 305.0 && parts.file.filename() == L"stutto_session_20261230_000000_1_0.jsonl");
    STUTTO_ASSERT(std::ranges::is_sorted(parts.recording.records, {}, &AiRecord::time_utc));

    const fs::path broken = dir / "stutto_session_20261231_000000_1_0.jsonl";
    { std::ofstream(broken) << "not a record\n"; }
    AiReadResult read = read_latest_recording(dir);
    STUTTO_ASSERT(read.status == Status::CannotRead && read.file == broken);
    { // ほかのアプリが開いていて読めない
        const HANDLE other = CreateFileW(broken.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        STUTTO_ASSERT(other != INVALID_HANDLE_VALUE);
        read = read_latest_recording(dir);
        CloseHandle(other);
        STUTTO_ASSERT(read.status == Status::CannotRead && read.file == broken);
    }
    // 項目の形が違っていても、落ちない
    { std::ofstream(broken) << R"({"type":"header","config_snapshot":[1],"started_utc":5})" "\n" R"({"type":"report","report":{"trigger":"x","diagnoses":{"a":1},"network":3,"event_context":null}})" "\n"
                               R"({"type":"summary","summary":{"total_triggers":"many","culprits":[1,{}],"network":{"status":7}}})" "\n" "[1,2]\n\n"; }
    read = read_latest_recording(dir);
    STUTTO_ASSERT(read.status == Status::Ok && make_ai_text(read.recording, PC_INFO).empty());
    fs::remove_all(dir);
}

// 一覧の件数が「記録の概要」と合うか。記録の途中で、対象を変更した時と、リセットした時も
void test_counts() {
    std::cout << "[TEST] the lists have the same counts as the summary\n";
    STUTTO_ASSERT(i18n::set_language("ja"));
    std::mt19937 random(20261229);
    const auto& scenarios = test::scenario_reports();
    size_t texts = 0;
    for (int round = 0; round < 60; ++round) {
        uint32_t pid = random() % 3 == 0 ? 0 : 1000 + random() % 2;
        Recorded recorded(pid);
        const size_t count = 1 + random() % 60;
        for (size_t i = 0; i < count; ++i) {
            if (random() % 25 == 0) recorded.benchmark.retarget(pid = random() % 3 == 0 ? 0 : 1000 + random() % 2);
            if (random() % 25 == 0) recorded.benchmark.reset();
            DiagnosticReport r = scenarios[random() % scenarios.size()];
            // 対象のアプリの記録だけが届く。対象を変更した直後は、前のアプリの物が遅れて届く事がある
            r.trigger.target_pid = pid != 0 && random() % 10 != 0 ? pid : 1000 + random() % 2;
            r.target_process = r.trigger.target_pid == 1000 ? GAME : "other.exe";
            recorded.add(r);
        }
        recorded.benchmark.set_network(measured(), recorded.benchmark.network_generation());
        recorded.stop();
        const std::wstring text = make_ai_text(recorded.recording, L"");
        const BenchmarkSummary& s = *recorded.recording.summary;
        STUTTO_ASSERT(text.empty() == (s.stutters_detected + s.audio_glitches_detected + s.network->recorded() == 0));
        if (text.empty()) continue;
        check_counts(text, s);
        ++texts;
    }
    std::cout << "  texts " << texts << "\n";
    STUTTO_ASSERT(texts > 40);
}

// カクつきがとても多い時と、PC の情報が長い時
void test_length() {
    std::cout << "[TEST] the text stays within the limit and keeps the worst records\n";
    std::mt19937 random(1);
    const auto& scenarios = test::scenario_reports();
    std::wstring long_info = PC_INFO;
    for (int i = 0; i < 400; ++i) long_info += L"・20:02:10 とても長い名前の設定: 変更前の値 → 変更後の値\n";
    for (const char* language : { "ja", "en" }) {
        STUTTO_ASSERT(i18n::set_language(language));
        for (const size_t count : { size_t{ 1 }, size_t{ 30 }, size_t{ 100 }, size_t{ 101 }, size_t{ 5000 } }) {
            for (const bool all_apps : { false, true }) {
                Recorded recorded(all_apps ? 0 : GAME_PID);
                for (size_t i = 0; i < count; ++i) {
                    DiagnosticReport r = scenarios[random() % scenarios.size()];
                    if (!all_apps) r = of_game(r);
                    r.trigger.duration_ms = 100.0 + static_cast<double>(random() % 100'000) / 100.0;
                    recorded.add(std::move(r));
                }
                recorded.benchmark.set_network(measured(), recorded.benchmark.network_generation());
                recorded.stop();
                const std::vector<AiRecord>& records = recorded.recording.records;
                if (records.empty()) continue;
                for (const std::wstring& info : { std::wstring(), PC_INFO, long_info }) {
                    const std::wstring text = make_ai_text(recorded.recording, info);
                    STUTTO_ASSERT(pasted_length(text) <= AI_TEXT_MAX_CHARS);
                    STUTTO_ASSERT(pasted_length(text) == text.size() + static_cast<size_t>(std::ranges::count(text, L'\n')));
                    check_counts(text, *recorded.recording.summary);
                    STUTTO_ASSERT(contains(text, tr("ai.pc_info_cut")) == (info == long_info));
                    if (count >= 5000) STUTTO_ASSERT_MSG(pasted_length(text) > AI_TEXT_MAX_CHARS - 600, pasted_length(text)); // 減らし過ぎない(4つの一覧の、あと1行ずつが入らない所まで)

                    // 一覧に残った物は、残らなかった物より影響が大きい。並びは、起きた順
                    const uint64_t total = recorded.recording.summary->stutters_detected - recorded.recording.summary->judder_episodes;
                    const size_t shown = listed(text, "ai.list_stutters", total);
                    if (count >= 5000) STUTTO_ASSERT_MSG(shown >= 5 && shown == listed(text, "ai.list_network", recorded.recording.summary->network->recorded()), shown); // どの一覧も、同じ件数まで減らす
                    if (count == 30 && info != long_info) STUTTO_ASSERT_MSG(shown == total, shown);
                    std::vector<const AiRecord*> stutters;
                    for (const AiRecord& r : records) if (r.kind == AiRecord::Kind::Stutter) stutters.push_back(&r);
                    std::ranges::stable_sort(stutters, std::greater{}, &AiRecord::ms);
                    stutters.resize(shown);
                    std::ranges::sort(stutters);
                    size_t at = 0;
                    for (const AiRecord* r : stutters) {
                        const std::wstring time = ui::local_time(r->time_utc, ui::TimeStyle::DateTime).substr(11, 8);
                        at = text.find(time + L" | ", at);
                        STUTTO_ASSERT_MSG(at != std::wstring::npos, narrow(time));
                    }
                }
            }
        }
    }
}

// その記録に無い物についての指示は入れない
void test_prompt() {
    std::cout << "[TEST] the prompt explains only what the recording contains\n";
    const auto text_of = [](auto&& matches, std::wstring_view info) {
        Recorded recorded;
        for (const auto& r : test::scenario_reports()) if (matches(r)) recorded.add(of_game(r));
        recorded.stop();
        return make_ai_text(recorded.recording, info);
    };
    for (const char* language : { "ja", "en" }) {
        STUTTO_ASSERT(i18n::set_language(language));
        const std::wstring gpu_rule = trf("ai.rule_gpu", { { "cause", tr("cause.gpu_pipeline_stall") } });
        const auto causes = [](const DiagnosticReport& r, std::string_view name) {
            return std::ranges::any_of(r.diagnoses, [&](const Diagnosis& d) { return d.hypothesis == name; });
        };
        const std::wstring network = text_of([](const auto& r) { return r.network.has_value(); }, L"");
        STUTTO_ASSERT(contains(network, tr("ai.rule_network_report")) && !contains(network, gpu_rule) && !contains(network, tr("ai.intro_pc")));
        STUTTO_ASSERT(contains(network, tr("ai.interruption")) && contains(network, tr("ai.delay")) && contains(network, tr("network.place_outside_home")));
        const std::wstring gpu = text_of([&](const auto& r) { return causes(r, "gpu_pipeline_stall"); }, PC_INFO);
        STUTTO_ASSERT(contains(gpu, gpu_rule) && !contains(gpu, tr("ai.rule_network_report")) && contains(gpu, tr("ai.intro_pc")));
        const std::wstring changes = trf("ai.rule_changes", { { "heading", tr("pcinfo.changes_heading") } });
        STUTTO_ASSERT(!contains(gpu, changes));
        STUTTO_ASSERT(contains(text_of([&](const auto& r) { return causes(r, "gpu_pipeline_stall"); }, PC_INFO + L"\n" + tr("pcinfo.changes_heading") + L"\n"), changes));
        STUTTO_ASSERT(!contains(gpu, tr("ai.rule_other_apps")));
        // 本物の PC の情報: 初めの行が見出しになり、ファイルについての説明の行は入らない
        const std::wstring info = std::wstring(tr("pcinfo.title")) + L"\n" + tr("pcinfo.about") + L"\n\nCPU\n";
        const std::wstring with_info = text_of([&](const auto& r) { return causes(r, "gpu_pipeline_stall"); }, info);
        STUTTO_ASSERT(!contains(with_info, tr("pcinfo.about")) && contains(with_info, std::wstring(L"\n# ") + tr("pcinfo.title") + L"\n\nCPU\n"));
    }
}

void test_nothing() {
    std::cout << "[TEST] nothing is made from a recording without records\n";
    STUTTO_ASSERT(make_ai_text({}, PC_INFO).empty());
    Recorded recorded;
    recorded.stop();
    STUTTO_ASSERT(make_ai_text(recorded.recording, PC_INFO).empty());
    // 小さなカクつきだけの時も、一覧に並べる物が無い
    DiagnosticReport small_one = of_game(test::scenario_reports().front());
    small_one.trigger.source = TriggerSource::DXGI_PRESENT_STUTTER;
    small_one.trigger.reason = TriggerReason::STATIC_THRESHOLD;
    small_one.trigger.duration_ms = 5.0;
    small_one.network.reset();
    small_one.event_context = {};
    Recorded minor;
    minor.add(small_one);
    minor.stop();
    STUTTO_ASSERT(minor.recording.summary->minor_stutters == 1 && make_ai_text(minor.recording, PC_INFO).empty());
}

void test_latest() {
    std::cout << "[TEST] the recording made after the app started is kept until it is cleared\n";
    std::vector<DiagnosticReport> reports;
    for (const DiagnosticReport& report : test::scenario_reports()) reports.push_back(of_game(report));
    // 一覧に並べる物の数(カクつき・不規則なフレーム間隔・音切れ)が、まとめの数と合うか
    const auto matches = [](const AiRecording& recording) {
        const auto count = [&](auto... kinds) {
            return static_cast<uint64_t>(std::ranges::count_if(recording.records, [&](const AiRecord& r) { return ((r.kind == kinds) || ...); }));
        };
        using enum AiRecord::Kind;
        return recording.summary && count(Stutter, UnevenFrames) == recording.summary->stutters_detected && count(Audio) == recording.summary->audio_glitches_detected;
    };

    LatestRecording latest;
    SessionBenchmark benchmark(QPC);
    benchmark.retarget(GAME_PID);
    STUTTO_ASSERT(!latest.get(&benchmark));

    // 記録中: 記録するスレッドが足している間に、画面のスレッドが読む
    latest.start();
    std::atomic<bool> done{false};
    std::thread recorder([&] {
        for (size_t i = 0; i < 4000; ++i) latest.add(reports[i % reports.size()], &benchmark);
        done = true;
    });
    size_t looked = 0, wrong = 0;
    while (!done) {
        const auto now = latest.get(&benchmark);
        if (!now || !matches(*now)) ++wrong;
        ++looked;
    }
    recorder.join();
    std::cout << "  read " << looked << " times while recording\n";
    STUTTO_ASSERT_MSG(looked > 0 && wrong == 0, wrong);

    // 停止した後は、「記録の概要」をリセットしても、停止した時の数のまま
    benchmark.freeze_duration();
    const BenchmarkSummary summary = benchmark.get_summary();
    latest.stop(summary);
    const std::wstring text = make_ai_text(*latest.get(&benchmark), L"");
    benchmark.reset();
    const auto stopped = latest.get(&benchmark);
    STUTTO_ASSERT(stopped && matches(*stopped) && summary.stutters_detected > 0 && stopped->summary->stutters_detected == summary.stutters_detected);
    STUTTO_ASSERT(!text.empty() && make_ai_text(*stopped, L"") == text);

    // もう一度始めると、前の記録は残らない
    latest.start();
    STUTTO_ASSERT(latest.get(&benchmark) && latest.get(&benchmark)->records.empty() && !latest.get(&benchmark)->started_utc.empty());
    latest.add(reports.front(), &benchmark);
    STUTTO_ASSERT(latest.get(&benchmark)->records.size() <= 1);

    // 「消去」を押した後
    latest.forget();
    STUTTO_ASSERT(!latest.get(&benchmark));
    latest.add(reports.front(), &benchmark);
    latest.stop(summary);
    STUTTO_ASSERT(!latest.get(&benchmark));
}

int read_real(const fs::path& dir, const fs::path& out, const std::string& language) {
    STUTTO_ASSERT(i18n::set_language(language));
    const auto start = std::chrono::steady_clock::now();
    const AiReadResult read = read_latest_recording(dir);
    const auto middle = std::chrono::steady_clock::now();
    const std::wstring text = make_ai_text(read.recording, load_pc_info(dir));
    const auto end = std::chrono::steady_clock::now();
    const auto ms = [](auto d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
    std::cout << "status " << static_cast<int>(read.status) << ", file " << narrow(read.file.filename().native()) << ", records " << read.recording.records.size()
              << ", length " << pasted_length(text) << ", read " << ms(middle - start) << " ms, text " << ms(end - middle) << " ms\n";
    std::ofstream(out, std::ios::binary) << narrow(text);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        if (argc >= 4 && std::wstring_view(argv[1]) == L"--read") return read_real(argv[2], argv[3], argc > 4 ? narrow(argv[4]) : "ja");
        STUTTO_ASSERT(i18n::set_language("en"));
        (void)test::scenario_reports(); // 英語のまま動かす(文の中身を調べる場面があるため)
        test_nothing();
        test_files();
        test_without_summary();
        test_which_file();
        test_counts();
        test_latest();
        test_length();
        test_prompt();
        std::cout << ">>> All tests of the text for an AI PASSED! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[TEST FAILED] " << e.what() << "\n";
        return 1;
    }
}
