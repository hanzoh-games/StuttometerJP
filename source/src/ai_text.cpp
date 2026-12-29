// AI に渡す文(「AI 用にコピー」)を作る。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/ai_text.hpp"

#include "stuttometer/i18n.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/ui_text.hpp"
#include "stuttometer/internal/network_report.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <system_error>
#include <utility>

namespace stuttometer {

using json = nlohmann::json;

namespace {

constexpr std::size_t MAX_LISTED = 100;         // 1つの一覧に並べる件数の上限
constexpr std::size_t MIN_CHARS_FOR_LISTS = 2'500; // PC の情報が長い時に、一覧のために空けておく文字数

// ---------------------------------------------------------------------------------------------
// 保存した JSON を読む。項目が無い時と、形が違う時は、0 か空にする

const json& child(const json& j, const char* key) {
    static const json none;
    if (!j.is_object()) return none;
    const auto it = j.find(key);
    return it != j.end() ? *it : none;
}

double number(const json& j, const char* key) {
    const json& value = child(j, key);
    return value.is_number() ? value.get<double>() : 0.0;
}

std::optional<double> number_if_any(const json& j, const char* key) {
    const json& value = child(j, key);
    return value.is_number() ? std::optional(value.get<double>()) : std::nullopt;
}

template <std::unsigned_integral I>
void read_count(const json& j, const char* key, I& out) {
    const json& value = child(j, key);
    if (value.is_number_unsigned()) out = static_cast<I>((std::min)(value.get<uint64_t>(), uint64_t{(std::numeric_limits<I>::max)()}));
}

std::string text(const json& j, const char* key) {
    const json& value = child(j, key);
    return value.is_string() ? value.get<std::string>() : std::string();
}

bool flag(const json& j, const char* key) {
    const json& value = child(j, key);
    return value.is_boolean() && value.get<bool>();
}

// 名前から、種類の値に戻す(name_of は、保存する時に使う関数)
template <typename Enum, typename NameOf>
Enum value_named(std::string_view name, std::initializer_list<Enum> values, NameOf name_of, Enum otherwise) {
    for (const Enum value : values) {
        if (name_of(value) == name) return value;
    }
    return otherwise;
}

NetworkPlace place_from(const std::string& name) {
    using enum NetworkPlace;
    return value_named(name, { InsideHome, OutsideHome }, network_place_to_string, Unknown);
}

NetworkSummary network_summary_from(const json& j) {
    NetworkSummary s;
    using enum NetworkStatus;
    s.status = value_named(text(j, "status"), { Off, AllApps, GameNotFound, NoConnection, Failed, Measured }, network_status_to_string, Off);
    s.usual_ms = number(j, "usual_response_ms");
    s.max_ms = number(j, "slowest_response_ms");
    s.stopped_max_ms = number_if_any(j, "longest_receiving_stopped_ms");
    read_count(j, "responses", s.responses);
    read_count(j, "resent_packets", s.resent_packets);
    s.threshold_ms = number(j, "recorded_when_slower_than_usual_by_ms");
    read_count(j, "delays_recorded", s.delays);
    read_count(j, "interruptions_recorded", s.interruptions);
    const json& places = child(j, "recorded_by_place");
    read_count(places, "inside_home", s.inside_home);
    read_count(places, "outside_home", s.outside_home);
    read_count(places, "unknown", s.place_unknown);
    const json& router = child(j, "router");
    s.router_usual_ms = number_if_any(router, "usual_response_ms");
    s.router_max_ms = number_if_any(router, "slowest_response_ms");
    read_count(router, "replies", s.router_replies);
    read_count(router, "no_replies", s.router_no_replies);
    read_count(child(j, "measurement"), "enable_error", s.enable_error); // 測れなかった理由の文に使う
    return s;
}

// ---------------------------------------------------------------------------------------------
// 保存したファイルを読む

constexpr std::wstring_view SESSION_PREFIX = L"stutto_session_";
constexpr std::wstring_view SESSION_EXTENSION = L".jsonl";
constexpr std::wstring_view PART_MARK = L"_part";
constexpr std::wstring_view REPORT_PREFIX = L"stutto_report_";
constexpr std::wstring_view REPORT_EXTENSION = L".json";

// 1回の記録を、1つか、続きのあるいくつかのファイルに保存した物
struct SessionFiles {
    std::wstring started;                          // 名前にある日時(20261229_200000)
    std::filesystem::file_time_type written;       // 最後に書いた時刻
    std::map<uint32_t, std::filesystem::path> parts; // 何番目のファイルか → 場所
};

// カクつき1件を1つのファイルに保存した物
struct ReportFile {
    uint32_t number{0}; // その記録の中で、何件目か
    std::filesystem::file_time_type written;
    std::filesystem::path path;
};

std::optional<uint32_t> leading_number(std::wstring_view digits) {
    uint64_t value = 0;
    std::size_t used = 0;
    for (; used < digits.size() && digits[used] >= L'0' && digits[used] <= L'9' && value <= 0xFFFFFFFFull; ++used) {
        value = value * 10 + static_cast<uint64_t>(digits[used] - L'0');
    }
    return (used == 0 || value > 0xFFFFFFFFull) ? std::nullopt : std::optional(static_cast<uint32_t>(value));
}

struct FoundFiles {
    std::map<std::wstring, SessionFiles> sessions; // 続きの番号を除いた名前 → ファイル
    std::vector<ReportFile> reports;               // 新しい順
};

FoundFiles find_files(const std::filesystem::path& dir) {
    FoundFiles found;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code item_error;
        if (!it->is_regular_file(item_error)) continue;
        const std::filesystem::path& path = it->path();
        const std::filesystem::file_time_type written = it->last_write_time(item_error);
        if (item_error) continue;
        std::wstring name = path.stem().native();
        const std::wstring extension = path.extension().native();
        if (name.starts_with(SESSION_PREFIX) && extension == SESSION_EXTENSION) {
            uint32_t part = 1;
            if (const std::size_t mark = name.rfind(PART_MARK); mark != std::wstring::npos) {
                part = leading_number(std::wstring_view(name).substr(mark + PART_MARK.size())).value_or(1);
                name.erase(mark);
            }
            SessionFiles& session = found.sessions[name];
            session.started = name.substr(SESSION_PREFIX.size(), std::size("20261229_200000") - 1);
            session.written = session.parts.empty() ? written : (std::max)(session.written, written);
            session.parts.emplace(part, path);
        } else if (name.starts_with(REPORT_PREFIX) && extension == REPORT_EXTENSION) {
            if (const auto number = leading_number(std::wstring_view(name).substr(REPORT_PREFIX.size()))) {
                found.reports.push_back({ *number, written, path });
            }
        }
    }
    std::ranges::sort(found.reports, [](const ReportFile& a, const ReportFile& b) { return a.written > b.written; });
    return found;
}

// フレームの表は、AI に渡す文に使わない。行のほとんどを占めるので、読む前に外す
void drop_frame_timeline(std::string& line) {
    constexpr std::string_view KEY = R"("frame_timeline":[)";
    const std::size_t key = line.find(KEY);
    if (key == std::string::npos) return;
    const std::size_t first = key + KEY.size();
    const std::size_t last = line.find(']', first);
    if (last != std::string::npos) line.erase(first, last - first);
}

std::optional<int64_t> utc_ms(const std::string& utc) {
    int y = 0, h = 0, mi = 0, s = 0, ms = 0;
    unsigned mo = 0, d = 0;
    if (sscanf_s(utc.c_str(), "%4d-%2u-%2uT%2d:%2d:%2d.%3d", &y, &mo, &d, &h, &mi, &s, &ms) < 6) return std::nullopt;
    using namespace std::chrono;
    const sys_days day{ year{ y } / month{ mo } / std::chrono::day{ d } };
    return duration_cast<milliseconds>(day.time_since_epoch()).count() + ((h * 60LL + mi) * 60 + s) * 1000 + ms;
}

// 保存した記録を、1件ずつ受け取って集める
class Collector {
public:
    void header(const json& line) {
        recording_.started_utc = text(line, "started_utc");
        target_ = text(child(line, "config_snapshot"), "target_process");
    }
    void summary(const json& line) {
        if (line.contains("total_triggers")) recording_.summary = summary_from_json(line);
    }
    void report(const json& line) { reports_.push_back(report_from_json(line)); }

    AiRecording finish() {
        for (const DiagnosticReport& report : reports_) recording_.add(report);
        if (!recording_.summary) {
            recording_.summary = counted_again();
            recording_.summary_was_saved = false;
        }
        return std::move(recording_);
    }

private:
    // まとめの行が無い時に、記録中と同じ数え方で作り直す
    BenchmarkSummary counted_again() const {
        if (reports_.empty()) return {};
        uint32_t pid = 0;
        for (const DiagnosticReport& report : reports_) {
            if (!target_.empty() && report.target_process == target_ && report.trigger.target_pid != 0) pid = report.trigger.target_pid;
        }
        const uint64_t frequency = reports_.front().qpc_frequency;
        SessionBenchmark counter(frequency != 0 ? frequency : 10'000'000);
        if (pid != 0) counter.retarget(pid);
        for (const DiagnosticReport& report : reports_) counter.ingest_report(report);

        BenchmarkSummary summary = counter.get_summary();
        if (!target_.empty()) summary.target_process = target_;
        const auto from = utc_ms(recording_.started_utc.empty() ? reports_.front().timestamp_utc : recording_.started_utc);
        const auto to = utc_ms(reports_.back().timestamp_utc);
        if (from && to && *to > *from) summary.duration_ms = static_cast<double>(*to - *from);
        return summary;
    }

    AiRecording recording_;
    std::vector<DiagnosticReport> reports_;
    std::string target_;
};

// 読めた行が1つも無い時は false
bool read_session(const SessionFiles& session, Collector& collector) {
    bool any = false;
    for (const auto& [part, path] : session.parts) {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open()) return false;
        for (std::string line; std::getline(file, line); ) {
            drop_frame_timeline(line);
            const json entry = json::parse(line, nullptr, false);
            if (entry.is_discarded()) continue; // 書いている途中で終わった行
            const std::string type = text(entry, "type");
            if (type == "header") {
                if (part == session.parts.begin()->first) collector.header(entry);
            } else if (type == "report") {
                collector.report(child(entry, "report"));
            } else if (type == "summary") {
                collector.summary(child(entry, "summary"));
            } else {
                continue;
            }
            any = true;
        }
    }
    return any;
}

// 一番新しいファイルから、番号が小さくなる間をさかのぼると、最後の1回分になる
std::vector<ReportFile> last_session_reports(const std::vector<ReportFile>& newest_first) {
    std::vector<ReportFile> session;
    for (const ReportFile& file : newest_first) {
        if (!session.empty() && file.number >= session.back().number) break;
        session.push_back(file);
    }
    std::ranges::reverse(session);
    return session;
}

bool read_reports(const std::vector<ReportFile>& files, Collector& collector) {
    bool any = false;
    for (const ReportFile& file : files) {
        std::ifstream in(file.path, std::ios::binary);
        const json report = json::parse(in, nullptr, false);
        if (!report.is_object()) continue;
        collector.report(report);
        any = true;
    }
    return any;
}

// ---------------------------------------------------------------------------------------------
// 文にする

struct LocalMoment {
    std::wstring date; // 2026-12-29
    std::wstring time; // 20:02:10
};

LocalMoment local_moment(const std::string& utc) {
    const std::wstring moment = ui::local_time(utc, ui::TimeStyle::DateTime); // 2026-12-29 20:02:10.204
    if (moment.size() < 19 || moment[10] != L' ') return { {}, moment };
    return { moment.substr(0, 10), moment.substr(11, 8) };
}

std::wstring ms_text(double ms) { return trf("copy.ms", { { "ms", ms, ms < 9.95 ? 1 : 0 } }); }

// 「割り込み処理 73%(nvlddmkm.sys、7.5 ms)、GPU 処理待ち 35%」
std::wstring causes_text(const std::vector<AiRecord::Cause>& causes) {
    const std::wstring& separator = i18n::current_language().list_separator;
    std::wstring out;
    for (const AiRecord::Cause& cause : causes) {
        std::wstring details = cause.part.empty() ? std::wstring() : ui::part_name(cause.part);
        if (cause.part_ms > 0.0) {
            if (!details.empty()) details += separator;
            details += ms_text(cause.part_ms);
        }
        const std::wstring name = trf("ai.cause", { { "name", ui::cause_name(cause.hypothesis) }, { "percent", cause.confidence * 100.0, 0 } });
        if (!out.empty()) out += separator;
        out += details.empty() ? name : trf("ai.cause_details", { { "cause", name }, { "details", details } });
    }
    return out.empty() ? ui::cause_name("unattributed") : out;
}

bool has_scene_mark(const AiRecord& record) {
    return record.scene == EventContextClass::LOADING_SCREEN || record.scene == EventContextClass::STATE_TRANSITION;
}

struct List {
    AiRecord::Kind kind{};
    const char* title{nullptr};
    std::vector<const AiRecord*> records; // 起きた順
};

// 影響が大きい物から max_count 件まで(起きた順)
std::vector<const AiRecord*> worst(const List& list, std::size_t max_count) {
    std::vector<const AiRecord*> records = list.records;
    if (records.size() <= max_count) return records;
    const auto weight = [](const AiRecord* r) { return r->kind == AiRecord::Kind::Audio ? static_cast<double>(r->glitches) : r->ms; };
    std::ranges::stable_sort(records, std::greater{}, weight);
    records.resize(max_count);
    std::ranges::sort(records); // 1つの並びの中の場所なので、起きた順に戻る
    return records;
}

std::wstring joined(const std::vector<std::wstring>& cells) {
    std::wstring out;
    for (const std::wstring& cell : cells) {
        if (&cell != cells.data()) out += L" | ";
        out += cell;
    }
    return out;
}

std::wstring list_text(const List& list, std::size_t max_count, const std::string& target, std::wstring date) {
    using Kind = AiRecord::Kind;
    const std::vector<const AiRecord*> shown = worst(list, max_count);
    const bool with_app = std::ranges::any_of(shown, [&](const AiRecord* r) { return r->process != target; });
    const bool with_scene = list.kind != Kind::Network && std::ranges::any_of(shown, [](const AiRecord* r) { return has_scene_mark(*r); });

    std::wstring out = L"## ";
    out += trf(shown.size() == list.records.size() ? "ai.list_all" : "ai.list_part",
               { { "title", tr(list.title) }, { "count", shown.size() }, { "total", list.records.size() } });
    out += L"\n\n";

    std::vector<std::wstring> columns{ tr("list.col_time") };
    if (with_app) columns.push_back(tr("ai.col_app"));
    switch (list.kind) {
        case Kind::Stutter:      columns.push_back(tr("copy.col_stall")); break;
        case Kind::UnevenFrames: columns.push_back(tr("ai.col_lasted")); break;
        case Kind::Audio:        columns.push_back(tr("copy.col_count")); break;
        case Kind::Network:
            for (const char* key : { "ai.col_kind", "ai.col_response", "ai.col_receiving", "copy.network_place" }) columns.push_back(tr(key));
            break;
    }
    if (list.kind != Kind::Network) columns.push_back(tr("ai.col_causes"));
    if (with_scene) columns.push_back(tr("ai.col_scene"));
    out += joined(columns) + L"\n";

    for (const AiRecord* r : shown) {
        const LocalMoment moment = local_moment(r->time_utc);
        // 日付は、変わった時だけ書く
        std::vector<std::wstring> cells{ moment.date == date ? moment.time : moment.date + L" " + moment.time };
        date = moment.date;
        if (with_app) cells.push_back(r->process.empty() ? std::wstring(L"-") : ui::part_name(r->process));
        if (r->network) {
            const NetworkEvent& e = *r->network;
            cells.push_back(tr(e.interruption ? "ai.interruption" : "ai.delay"));
            cells.push_back(e.late_reply() ? ms_text(e.response_ms) : std::wstring(L"-"));
            cells.push_back(e.missing_received_data() ? ms_text(e.stopped_ms) : std::wstring(L"-"));
            cells.push_back(ui::network_place_name(e.place));
        } else {
            cells.push_back(r->kind == Kind::Audio ? std::to_wstring(r->glitches) : ms_text(r->ms));
            cells.push_back(causes_text(r->causes));
            if (has_scene_mark(*r)) cells.push_back(ui::scene_name(r->scene));
        }
        out += joined(cells) + L"\n";
    }
    return out + L"\n";
}

// 記録の途中でまとめがやり直された時(対象を変更した時や「リセット」を押した時)は、まとめで数えた分だけを残す。
// 数える物の決め方は、SessionBenchmark::ingest_report と同じ
std::vector<AiRecord> counted_records(const std::vector<AiRecord>& records, const BenchmarkSummary& summary) {
    const uint64_t uneven = (std::min)(summary.judder_episodes, summary.stutters_detected);
    std::array<uint64_t, 4> left{ summary.stutters_detected - uneven, uneven, summary.audio_glitches_detected,
                                  summary.network ? summary.network->recorded() : records.size() }; // AiRecord::Kind の順
    std::vector<AiRecord> counted;
    for (auto it = records.rbegin(); it != records.rend(); ++it) {
        if (summary.target_pid != 0 && it->target_pid != 0 && it->target_pid != summary.target_pid) continue;
        uint64_t& rest = left[static_cast<std::size_t>(it->kind)];
        if (rest == 0) continue;
        --rest;
        counted.push_back(*it);
    }
    std::ranges::reverse(counted);
    return counted;
}

// AI への指示。その記録に無い物についての行は入れない
struct PromptParts {
    bool pc_info{false};
    bool changed_settings{false};
    bool gpu_wait{false};
    bool other_apps{false};
    bool network{false};  // 通信の遅延が記録されている
    bool measured{false}; // 通信を測っている
};

std::wstring prompt_text(const PromptParts& has) {
    std::wstring out;
    const auto line = [&out](std::wstring_view text) {
        out += text;
        out += L'\n';
    };
    line(tr("ai.intro"));
    if (has.pc_info) line(tr("ai.intro_pc"));
    line(tr("ai.request"));
    line(L"");
    line(tr("ai.order"));
    for (const char* key : { "ai.order_1", "ai.order_2", "ai.order_3", "ai.order_4", "ai.order_5" }) line(tr(key));
    line(L"");
    line(tr("ai.rules"));
    line(tr("ai.rule_words"));
    line(tr("ai.rule_time"));
    if (has.changed_settings) line(trf("ai.rule_changes", { { "heading", tr("pcinfo.changes_heading") } }));
    line(tr("ai.rule_seconds"));
    line(tr("ai.rule_group"));
    if (has.other_apps) line(tr("ai.rule_other_apps"));
    if (has.gpu_wait) line(trf("ai.rule_gpu", { { "cause", tr("cause.gpu_pipeline_stall") } }));
    if (has.network) {
        line(trf("ai.rule_network", { { "title", tr("ai.list_network") } }));
        line(tr("ai.rule_network_report"));
        line(trf("ai.rule_network_place", { { "place", tr("copy.network_place") }, { "inside", tr("network.place_inside_home") },
                                            { "outside", tr("network.place_outside_home") } }));
    }
    if (has.measured) line(tr("ai.rule_server"));
    line(tr("ai.rule_guess"));
    line(tr("ai.rule_ask"));
    line(tr("ai.rule_dont"));
    line(tr("ai.rule_length"));
    return out;
}

// 貼り付けた文の中では、初めの行を見出しにして、ファイルについての説明の行を外す
std::wstring pc_info_section(std::wstring_view pc_info) {
    const std::wstring about = tr("pcinfo.about") + std::wstring(L"\n");
    std::wstring out = L"# " + std::wstring(pc_info);
    if (const std::size_t pos = out.find(about); pos != std::wstring::npos) out.erase(pos, about.size());
    return out;
}

// max_chars に収まる所の、行の終わりまでにする
std::wstring shortened(std::wstring text, std::size_t max_chars) {
    if (pasted_length(text) <= max_chars) return text;
    const std::wstring note = tr("ai.pc_info_cut") + std::wstring(L"\n");
    const std::size_t room = max_chars > pasted_length(note) ? max_chars - pasted_length(note) : 0;
    std::size_t used = 0, end = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        used += text[i] == L'\n' ? 2 : 1;
        if (used > room) break;
        if (text[i] == L'\n') end = i + 1;
    }
    text.resize(end);
    return text + note;
}

} // namespace

void AiRecording::add(const DiagnosticReport& report) {
    if (should_suppress_event_context(report.event_context)) return;
    const TriggerInfo& trigger = report.trigger;
    AiRecord record;
    record.time_utc = report.timestamp_utc;
    record.process = report.target_process;
    record.target_pid = trigger.target_pid;
    record.scene = report.event_context.classification;
    if (report.network) {
        record.kind = AiRecord::Kind::Network;
        record.ms = report.network->longest_ms();
        record.network = report.network;
        record.network->responses.clear();
        records.push_back(std::move(record));
        return;
    }
    if (trigger.source == TriggerSource::AUDIO_GLITCH) {
        record.kind = AiRecord::Kind::Audio;
        record.glitches = trigger.glitch_count;
    } else {
        const double vblank_ms = report.hardware_vblank_ms > 0.0 ? report.hardware_vblank_ms : report.present_threshold_ms;
        if (classify_severity(trigger, vblank_ms) < MetricSeverity::WARNING) return;
        const bool uneven = trigger.source == TriggerSource::FRAME_PACING_JUDDER || trigger.reason == TriggerReason::CADENCE_JUDDER;
        record.kind = uneven ? AiRecord::Kind::UnevenFrames : AiRecord::Kind::Stutter;
        record.ms = std::isfinite(trigger.duration_ms) ? (std::max)(0.0, trigger.duration_ms) : 0.0;
    }
    for (const Diagnosis& diagnosis : report.diagnoses) {
        AiRecord::Cause cause;
        cause.hypothesis = diagnosis.hypothesis;
        cause.confidence = std::isfinite(diagnosis.confidence) ? diagnosis.confidence : 0.0;
        const EvidenceItem* evidence = diagnosis.evidence.empty() ? nullptr : &diagnosis.evidence.front();
        // 一番の原因には、結び付けたアプリやドライバーの名前がある。名前でない物(「ハードウェア」など)は書かない
        std::string part = &diagnosis == report.diagnoses.data() ? report.attribution_process
            : (evidence && diagnosis.hypothesis == "dpc_isr_spike") ? evidence->driver_module : std::string();
        if (constexpr std::string_view OWNER = " (System)"; part.ends_with(OWNER)) part.resize(part.size() - OWNER.size());
        if (part.find('.') != std::string::npos && part != report.target_process) cause.part = part;
        if (evidence) {
            const double ms = evidence->duration_us / 1000.0;
            if (std::abs(ms - record.ms) > record.ms * 0.1) cause.part_ms = ms;
        }
        record.causes.push_back(std::move(cause));
    }
    records.push_back(std::move(record));
}

void LatestRecording::start() {
    std::lock_guard lock(mutex_);
    recording_.emplace().started_utc = utc_time_text(std::chrono::system_clock::now());
}

void LatestRecording::add(const DiagnosticReport& report, SessionBenchmark* benchmark) {
    std::lock_guard lock(mutex_);
    if (benchmark) benchmark->ingest_report(report);
    if (recording_) recording_->add(report);
}

void LatestRecording::stop(const BenchmarkSummary& summary) {
    std::lock_guard lock(mutex_);
    if (recording_) recording_->summary = summary;
}

void LatestRecording::forget() {
    std::lock_guard lock(mutex_);
    recording_.reset();
}

std::optional<AiRecording> LatestRecording::get(const SessionBenchmark* benchmark) const {
    std::lock_guard lock(mutex_);
    std::optional<AiRecording> recording = recording_;
    if (recording && !recording->summary && benchmark) recording->summary = benchmark->get_summary();
    return recording;
}

DiagnosticReport report_from_json(const json& j) {
    DiagnosticReport report;
    report.timestamp_utc = text(j, "timestamp_utc");
    read_count(child(j, "environment"), "qpc_frequency_hz", report.qpc_frequency);
    const json& configuration = child(j, "configuration");
    report.present_threshold_ms = number(configuration, "present_threshold_ms");
    report.hardware_vblank_ms = number(configuration, "hardware_vblank_ms");

    const json& trigger = child(j, "trigger");
    TriggerInfo& t = report.trigger;
    {
        using enum TriggerSource;
        t.source = value_named(text(trigger, "source"), { DXGI_PRESENT_STUTTER, AUDIO_GLITCH, MANUAL, KERNEL_FRAME_STALL, DWM_GLITCH, FRAME_PACING_JUDDER, NETWORK },
                               trigger_source_to_string, NONE);
    }
    {
        using enum TriggerReason;
        t.reason = value_named(text(trigger, "reason"), { STATIC_THRESHOLD, RELATIVE_SPIKE, STATISTICAL_OUTLIER, CADENCE_JUDDER, AUDIO_BUFFER_UNDERRUN, DWM_COMPOSITOR_GLITCH },
                               trigger_reason_to_string, NONE);
    }
    report.target_process = text(trigger, "target_process");
    t.duration_ms = number(trigger, "duration_ms");
    t.baseline_avg_ms = number(trigger, "baseline_avg_ms");
    t.baseline_fps = number(trigger, "baseline_fps");
    t.spike_ratio = number(trigger, "spike_ratio");
    read_count(trigger, "trigger_timestamp_qpc", t.trigger_timestamp_qpc);
    read_count(trigger, "target_pid", t.target_pid);
    read_count(trigger, "glitch_count", t.glitch_count);
    read_count(trigger, "judder_alternations", t.judder_alternations);
    read_count(trigger, "judder_max_swing_q100", t.judder_max_swing_q100);

    const json& attribution = child(j, "attribution");
    {
        using enum AttributionTag;
        report.attribution = value_named(text(attribution, "tag"), { GAME_ENGINE, DWM_COMPOSITION, EXTERNAL_CONTENTION, NETWORK }, attribution_to_string, UNKNOWN);
    }
    report.attribution_process = text(attribution, "process");

    for (const json& d : child(j, "diagnoses")) {
        Diagnosis& diagnosis = report.diagnoses.emplace_back();
        diagnosis.hypothesis = text(d, "hypothesis");
        diagnosis.confidence = number(d, "confidence");
        for (const json& e : child(d, "evidence")) {
            EvidenceItem& evidence = diagnosis.evidence.emplace_back();
            evidence.driver_module = text(e, "driver_module");
            read_count(e, "duration_us", evidence.duration_us);
        }
    }

    const json& context = child(j, "event_context");
    {
        using enum EventContextClass;
        report.event_context.classification = value_named(text(context, "classification"), { GAMEPLAY, STATE_TRANSITION, LOADING_SCREEN }, event_context_class_to_string, UNCLASSIFIED);
    }
    report.event_context.policy_applied = flag(context, "policy_applied");

    if (const json& n = child(j, "network"); n.is_object()) {
        NetworkEvent& event = report.network.emplace();
        event.interruption = text(n, "kind") == "interruption";
        event.response_ms = number(n, "response_ms");
        event.stopped_ms = number(n, "receiving_stopped_ms");
        event.usual_ms = number(n, "usual_response_ms");
        event.threshold_ms = number(n, "recorded_when_slower_than_usual_by_ms");
        event.lasted_ms = number(n, "lasted_ms");
        event.connection_lost = flag(n, "connection_lost");
        event.place = place_from(text(n, "place"));
    }
    return report;
}

BenchmarkSummary summary_from_json(const json& j) {
    BenchmarkSummary s;
    s.target_process = text(j, "target_process");
    read_count(j, "target_pid", s.target_pid);
    s.is_monitor_all = s.target_pid == 0;
    s.duration_ms = number(j, "duration_ms");
    read_count(j, "total_frames", s.total_frames);
    read_count(j, "stutters_detected", s.stutters_detected);
    read_count(j, "minor_stutters", s.minor_stutters);
    s.minor_stall_ms = number(j, "minor_stall_ms");
    read_count(j, "suppressed_transitions", s.suppressed_transitions);
    read_count(j, "total_triggers", s.total_triggers);
    read_count(j, "audio_glitches_detected", s.audio_glitches_detected);
    read_count(j, "dropped_pause_frames", s.dropped_pause_frames);
    read_count(j, "unfocused_frames_excluded", s.unfocused_frames_excluded);
    s.redacted = flag(j, "redacted");

    const json& frames = child(j, "frametimes");
    s.frametimes.avg_fps = number(frames, "avg_fps");
    s.frametimes.p99_frametime_ms = number(frames, "p99_frametime_ms");
    s.frametimes.low_1pct_fps = number(frames, "low_1pct_fps");
    s.frametimes.p999_frametime_ms = number(frames, "p999_frametime_ms");
    s.frametimes.low_01pct_fps = number(frames, "low_01pct_fps");
    s.frametimes.max_frametime_ms = number(frames, "max_frametime_ms");

    s.net_stall_ms = number(j, "net_stall_ms");
    s.worst_stutter_ms = number(j, "worst_stutter_ms");
    s.worst_stutter_hypothesis = text(j, "worst_stutter_hypothesis");
    read_count(j, "judder_episodes", s.judder_episodes);
    s.judder_total_span_ms = number(j, "judder_total_span_ms");
    s.worst_judder_span_ms = number(j, "worst_judder_span_ms");

    const json& trend = child(j, "periodic_trend");
    s.periodic_trend.detected = flag(trend, "detected");
    s.periodic_trend.interval_sec = number(trend, "interval_sec");
    s.periodic_trend.jitter_sec = number(trend, "jitter_sec");
    read_count(trend, "matched_count", s.periodic_trend.matched_count);
    read_count(trend, "total_count", s.periodic_trend.total_count);
    s.periodic_trend.confidence = number(trend, "confidence");

    const json& cadence = child(j, "presentation_cadence");
    s.pacing_profile = pacing_profile_from_string(text(cadence, "pacing_profile"));
    {
        using enum BindingFloorSource;
        s.binding_floor_source = value_named(text(cadence, "binding_floor_source"), { DYNAMIC, STATIC }, binding_floor_source_to_string, NONE);
    }
    s.estimated_dynamic_floor_ms = number(cadence, "estimated_dynamic_floor_ms");
    s.estimated_binding_floor_ms = number(cadence, "estimated_binding_floor_ms");
    s.rolling_baseline_ms = number(cadence, "rolling_baseline_ms");
    s.rolling_fps = number(cadence, "rolling_fps");
    s.static_floor_ms = number(cadence, "static_floor_ms");

    for (const json& c : child(j, "culprits")) {
        HypothesisAttributionStat& cause = s.culprits.emplace_back();
        cause.hypothesis = text(c, "hypothesis");
        cause.top_driver_module = cause.top_driver = text(c, "top_driver");
        read_count(c, "count", cause.count);
        cause.total_stall_ms = number(c, "total_stall_ms");
        cause.avg_confidence_pct = number(c, "avg_confidence_pct");
        cause.stall_pct = number(c, "stall_pct");
    }
    if (const json& network = child(j, "network"); network.is_object()) s.network = network_summary_from(network);
    return s;
}

AiReadResult read_latest_recording(const std::filesystem::path& dir) {
    AiReadResult result;
    if (dir.empty()) return result;
    const FoundFiles found = find_files(dir);
    const auto newest = std::ranges::max_element(found.sessions, {}, [](const auto& item) { return std::pair(item.second.started, item.second.written); });
    const bool has_session = newest != found.sessions.end();
    if (!has_session && found.reports.empty()) return result;

    Collector collector;
    bool read = false;
    // 保存の仕方を途中で変更した時は、両方がある。新しい方を使う
    if (has_session && (found.reports.empty() || newest->second.written >= found.reports.front().written)) {
        result.file = newest->second.parts.begin()->second;
        read = read_session(newest->second, collector);
    } else {
        const std::vector<ReportFile> files = last_session_reports(found.reports);
        result.file = files.front().path;
        read = read_reports(files, collector);
        result.recording.deleted_records = files.front().number - (std::min)(files.front().number, 1u);
    }
    if (!read) {
        result.status = AiReadResult::Status::CannotRead;
        return result;
    }
    const uint32_t deleted = result.recording.deleted_records;
    result.recording = collector.finish();
    result.recording.deleted_records = deleted;
    result.status = AiReadResult::Status::Ok;
    return result;
}

std::size_t pasted_length(std::wstring_view text) noexcept {
    return text.size() + static_cast<std::size_t>(std::ranges::count(text, L'\n'));
}

std::wstring make_ai_text(const AiRecording& recording, std::wstring_view pc_info, std::size_t max_chars) {
    const BenchmarkSummary summary = recording.summary.value_or(BenchmarkSummary{});
    const std::vector<AiRecord> records = counted_records(recording.records, summary);
    if (records.empty()) return {};

    using Kind = AiRecord::Kind;
    std::array<List, 4> lists{ {
        { Kind::Stutter, "ai.list_stutters", {} }, { Kind::UnevenFrames, "copy.judder", {} },
        { Kind::Audio, "copy.audio", {} }, { Kind::Network, "ai.list_network", {} } } };
    PromptParts has;
    has.pc_info = !pc_info.empty();
    has.changed_settings = has.pc_info && pc_info.find(tr("pcinfo.changes_heading")) != std::wstring_view::npos;
    has.measured = summary.network && summary.network->status == NetworkStatus::Measured;
    for (const AiRecord& record : records) {
        lists[static_cast<std::size_t>(record.kind)].records.push_back(&record);
        has.network |= record.kind == Kind::Network;
        has.other_apps |= record.process != summary.target_process;
        has.gpu_wait |= std::ranges::any_of(record.causes, [](const AiRecord::Cause& cause) { return cause.hypothesis == "gpu_pipeline_stall"; });
    }

    const LocalMoment started = local_moment(recording.started_utc);
    std::wstring head = prompt_text(has) + L"\n--------------------------------------------------\n\n";
    if (!recording.started_utc.empty()) head += trf("ai.started", { { "time", started.date + L" " + started.time } }) + L"\n";
    head += trf("ai.duration_note", { { "duration", tr("copy.duration") } }) + L"\n";
    if (!recording.summary_was_saved) head += tr("ai.no_summary") + std::wstring(L"\n");
    if (recording.deleted_records > 0) head += trf("ai.deleted", { { "count", recording.deleted_records } }) + L"\n";
    head += L"\n" + utf8_to_utf16(summary.to_markdown(!recording.summary_was_saved)) + L"\n";

    const auto lists_text = [&](std::size_t max_count) {
        std::wstring out;
        for (const List& list : lists) {
            if (!list.records.empty()) out += list_text(list, max_count, summary.target_process, started.date);
        }
        return out;
    };
    std::wstring rows = lists_text(MAX_LISTED);
    std::wstring tail;
    if (has.pc_info) {
        const std::size_t kept_free = pasted_length(head) + (std::min)(pasted_length(rows), MIN_CHARS_FOR_LISTS);
        tail = shortened(pc_info_section(pc_info), max_chars > kept_free ? max_chars - kept_free : 0);
    }

    // 収まらない時は、1つの一覧に並べる件数を、収まる一番多い件数まで減らす
    const auto fits = [&] { return pasted_length(head) + pasted_length(rows) + pasted_length(tail) <= max_chars; };
    if (!fits()) {
        std::size_t few = 1, many = MAX_LISTED;
        while (many - few > 1) {
            const std::size_t middle = (few + many) / 2;
            rows = lists_text(middle);
            (fits() ? few : many) = middle;
        }
        rows = lists_text(few);
    }
    return head + rows + tail;
}

} // namespace stuttometer
