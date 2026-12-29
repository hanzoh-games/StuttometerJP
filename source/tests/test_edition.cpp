// Stuttometer（勝手に！）日本語版 で足した部分と、変えた動きの検査。
// (元の Stuttometer には無い)
//
// ・画面・通知・画像で共通に使う文の部品(ui_text)
// ・アプリからのメッセージの文が、1つ残らず日本語になるか
// ・自動で保存するファイルが、1個の最大サイズと保持するファイル数を超えないか。続きのファイルに、記録の抜けと重複が無いか
// ・保存先に書き込めない時に、別のフォルダに保存するか。同期されるフォルダでは、書き終わるまでファイルを開けないか
// ・終了したのに Windows の一覧に残っているゲームを、動いている物として扱わないか
// ・PC とゲームの設定の情報に、アカウント名・ユーザー名・PC 名・IP アドレスが混ざらないか
// ・保存する記録とコピーする文に、ユーザー名とファイルの場所が入らないか

#include "scenario_reports.hpp"
#include "test_common.hpp"
#include "stuttometer/etw_session.hpp"
#include "stuttometer/gui_config.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/json_reporter.hpp"
#include "stuttometer/pc_info.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/save_dir.hpp"
#include "stuttometer/session_benchmark.hpp"
#include "stuttometer/session_bundle.hpp"
#include "stuttometer/ui_text.hpp"
#include "stuttometer/internal/audio_layout.hpp"
#include "stuttometer/internal/process_watcher.hpp"
#include "stuttometer/internal/session_helpers.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cwctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <winsock2.h> // iphlpapi.h が使う型だけのため(ws2_32 の関数は使わない)
#include <ws2ipdef.h>
#include <windows.h>
#include <aclapi.h>
#include <iphlpapi.h>
#include <processsnapshot.h>
#include <tlhelp32.h>

namespace i18n = stuttometer::i18n;
namespace ui = stuttometer::ui;
using stuttometer::tr;
using stuttometer::trf;

namespace {

std::string narrow(std::wstring_view w) { return stuttometer::utf16_to_utf8(std::wstring(w)); }

bool contains(std::wstring_view text, std::wstring_view part) { return text.find(part) != std::wstring_view::npos; }

std::wstring all_text(const std::vector<ui::DetailLine>& lines) {
    std::wstring out;
    for (const auto& line : lines) out += line.label + L"\t" + line.value + L"\n";
    return out;
}

// 字の幅の代わり: 英数字は 8、ほかは 16
int fake_width(std::wstring_view s) {
    int w = 0;
    for (const wchar_t c : s) w += (c < 0x2E80) ? 8 : 16;
    return w;
}

// ---------------------------------------------------------------------------------------------

void test_local_time() {
    std::cout << "[TEST] times are shown in the time of this PC\n";
    // 別の方法(C の標準の関数)で変換した物と、同じになるか
    std::tm utc{};
    utc.tm_year = 126; utc.tm_mon = 11; utc.tm_mday = 28; utc.tm_hour = 12; utc.tm_min = 47; utc.tm_sec = 53;
    const std::time_t t = _mkgmtime(&utc);
    std::tm local{};
    localtime_s(&local, &t);
    wchar_t day[40]{}, only[40]{};
    std::wcsftime(day, std::size(day), L"%Y-%m-%d %H:%M:%S.204", &local);
    std::wcsftime(only, std::size(only), L"%H:%M:%S.204", &local);
    STUTTO_ASSERT(ui::local_time("2026-12-28T12:47:53.204Z", ui::TimeStyle::DateTime) == day);
    STUTTO_ASSERT(ui::local_time("2026-12-28T12:47:53.204Z", ui::TimeStyle::TimeOnly) == only);
    STUTTO_ASSERT(contains(ui::local_time("2026-12-28T12:47:53Z", ui::TimeStyle::TimeOnly), L".000"));
    // 時刻として読めない文字は、そのまま表示する
    STUTTO_ASSERT(ui::local_time("unknown", ui::TimeStyle::DateTime) == L"unknown");
    STUTTO_ASSERT(ui::local_time("", ui::TimeStyle::DateTime).empty());
    std::cout << "  2026-12-28T12:47:53.204Z -> " << narrow(day) << "\n";

    // 自動で保存するファイルの名前も、この PC の時刻
    const auto stamp = [] {
        const std::time_t now = std::time(nullptr);
        std::tm tm_now{};
        localtime_s(&tm_now, &now);
        char text[40]{};
        std::strftime(text, sizeof(text), "stutto_session_%Y%m%d_%H%M%S_", &tm_now);
        return std::string(text);
    };
    const std::string before = stamp();
    const std::string file = stuttometer::SessionBundleWriter::make_session_filename("C:/x").filename().string();
    const std::string after = stamp();
    STUTTO_ASSERT_MSG(file.starts_with(before) || file.starts_with(after), file);
    std::cout << "  " << file << "\n";
}

void test_numbers_and_vendors() {
    std::cout << "[TEST] digit grouping and GPU vendors\n";
    STUTTO_ASSERT(ui::grouped(0) == L"0");
    STUTTO_ASSERT(ui::grouped(999) == L"999");
    STUTTO_ASSERT(ui::grouped(1000) == L"1,000");
    STUTTO_ASSERT(ui::grouped(1234567) == L"1,234,567");
    STUTTO_ASSERT(ui::grouped(18446744073709551615ull) == L"18,446,744,073,709,551,615");

    ui::GpuVendor v{};
    STUTTO_ASSERT(ui::gpu_vendor_from_device_id(L"PCI\\VEN_1002&DEV_7550&SUBSYS_24331458&REV_C0\\6&1", v) && v == ui::GpuVendor::AMD);
    STUTTO_ASSERT(ui::gpu_vendor_from_device_id(L"PCI\\VEN_10DE&DEV_2F04&SUBSYS_89F31043", v) && v == ui::GpuVendor::NVIDIA);
    STUTTO_ASSERT(ui::gpu_vendor_from_device_id(L"PCI\\VEN_8086&DEV_E20B", v) && v == ui::GpuVendor::Intel);
    STUTTO_ASSERT(!ui::gpu_vendor_from_device_id(L"PCI\\VEN_1414&DEV_008E", v)); // Windows の仮の表示の機器
    STUTTO_ASSERT(!ui::gpu_vendor_from_device_id(L"ROOT\\DISPLAY\\0000", v));
    STUTTO_ASSERT(!ui::gpu_vendor_from_device_id(L"PCI\\VEN_10", v));
    STUTTO_ASSERT(!ui::gpu_vendor_from_device_id(L"", v));
    const auto found = ui::detect_gpu_vendors();
    STUTTO_ASSERT(found.size() <= 3);
    std::cout << "  this PC:";
    for (const auto g : found) std::cout << (g == ui::GpuVendor::AMD ? " AMD" : g == ui::GpuVendor::NVIDIA ? " NVIDIA" : " Intel");
    std::cout << "\n";
}

void test_guide() {
    std::cout << "[TEST] guide: frame generation steps for each GPU vendor\n";
    for (const char* language : { "ja", "en" }) {
        STUTTO_ASSERT(i18n::set_language(language));
        const std::wstring amd = tr("guide.fg_amd"), nvidia = tr("guide.fg_nvidia"), intel = tr("guide.fg_intel");
        const auto shown = [&](std::vector<ui::GpuVendor> vendors) {
            ui::GuideInput input;
            input.gpu_vendors = std::move(vendors);
            const std::wstring text = all_text(ui::guide_lines(input));
            STUTTO_ASSERT(contains(text, tr("guide.fg_game_steps"))); // ゲームの設定の手順は、いつも表示する
            // 有効にしたまま使う時の設定も、いつも、無効にする方法より前に表示する
            const std::size_t keep = text.find(tr("guide.fg_keep_steps")), off = text.find(tr("guide.fg_off_title"));
            STUTTO_ASSERT(keep != std::wstring::npos && off != std::wstring::npos && keep < off && off < text.find(tr("guide.fg_game_steps")));
            STUTTO_ASSERT(contains(text, tr("detail.save_off")));
            return std::array{ contains(text, amd + L"\t"), contains(text, nvidia + L"\t"), contains(text, intel + L"\t") };
        };
        using V = ui::GpuVendor;
        STUTTO_ASSERT((shown({ V::AMD }) == std::array{ true, false, false }));
        STUTTO_ASSERT((shown({ V::NVIDIA }) == std::array{ false, true, false }));
        STUTTO_ASSERT((shown({ V::Intel }) == std::array{ false, false, true }));
        STUTTO_ASSERT((shown({ V::NVIDIA, V::Intel }) == std::array{ false, true, true }));
        STUTTO_ASSERT((shown({}) == std::array{ true, true, true })); // 分からない時は、3社とも表示する
        // 案内に書く名前は、設定の画面に表示される名前と同じ
        for (const char* key : { "main.settings", "settings.unlock", "settings.mode", "settings.mode_static", "settings.fps_floor", "settings.save" }) {
            std::wstring name = tr(key);
            if (name.ends_with(L':')) name.pop_back();
            STUTTO_ASSERT(contains(tr("guide.fg_keep_steps"), name));
        }
    }
    STUTTO_ASSERT(i18n::set_language("ja"));
    ui::GuideInput input;
    input.save_dir = L"D:\\記録";
    input.logs = { L"[STUTTOMETER] Auto-saving session bundle enabled." };
    const std::wstring text = all_text(ui::guide_lines(input));
    STUTTO_ASSERT(contains(text, L"D:\\記録"));
    STUTTO_ASSERT(!contains(text, tr("detail.save_off")));
    STUTTO_ASSERT(contains(text, L"記録は自動的に保存されます"));
    STUTTO_ASSERT(!contains(text, L"Auto-saving"));
}

void test_wrapping() {
    std::cout << "[TEST] wrapping: width, line heads and nothing lost\n";
    const std::wstring samples[] = {
        L"ドライバー amdkmdag.sys の割り込み処理(DPC)が CPU コア 4 で 6.32 ms 続き、その間他の処理が停止しました。",
        L"「NVIDIA アプリ」→「グラフィックス」→「プログラム設定」でゲームを選択し、「ドライバー設定」の「Smooth Motion(スムーズ モーション)」を無効にしてください。",
        L"Driver nvlddmkm.sys executed a single DPC routine for 6.32ms on Core 4, stalling thread execution.",
        L"C:\\Users\\someone\\AppData\\Local\\Stuttometer\\Reports\\stutto_session_20261228_124753_1234567890.jsonl",
        L"", L"あ", L"a b", L"𠮷野家𠮷野家𠮷野家𠮷野家" };
    const std::wstring_view bad_head = L"、。,.」)]}・ー";
    const std::wstring_view bad_tail = L"「([{";
    for (const auto& sample : samples) {
        for (const int width : { 48, 80, 160, 333, 2000 }) {
            const auto lines = ui::wrap_text(sample, width, fake_width);
            STUTTO_ASSERT(!lines.empty());
            std::wstring joined;
            for (std::size_t i = 0; i < lines.size(); ++i) {
                STUTTO_ASSERT_MSG(fake_width(lines[i]) <= width, narrow(lines[i]));
                if (width >= 160 && lines.size() > 1) {
                    if (i > 0 && !lines[i].empty()) STUTTO_ASSERT_MSG(!contains(bad_head, lines[i].substr(0, 1)), narrow(lines[i]));
                    if (i + 1 < lines.size() && !lines[i].empty()) STUTTO_ASSERT_MSG(!contains(bad_tail, lines[i].substr(lines[i].size() - 1)), narrow(lines[i]));
                }
                joined += lines[i];
            }
            // 分ける所の空白のほかは、1文字も無くならない
            std::wstring a = sample, b = joined;
            std::erase(a, L' ');
            std::erase(b, L' ');
            STUTTO_ASSERT_MSG(a == b, narrow(joined));
        }
    }
    STUTTO_ASSERT(ui::wrap_text(L"1\n2\r\n3", 500, fake_width) == (std::vector<std::wstring>{ L"1", L"2", L"3" }));

    const std::vector<ui::DetailLine> lines = { { L"説明:", L"とても長い説明の文です。とても長い説明の文です。", {} }, {}, { {}, L"[1] とても長い根拠の文です。とても長い根拠の文です。", L"    " } };
    const std::wstring out = ui::compose_detail(lines, 260, 100, fake_width);
    STUTTO_ASSERT(out.starts_with(L"説明:\t"));
    STUTTO_ASSERT(contains(out, L"\r\n\t"));   // 2行目からは、値の位置から始まる
    STUTTO_ASSERT(contains(out, L"\r\n    ")); // 根拠の2行目からは、頭を下げる
    STUTTO_ASSERT(out.ends_with(L"\r\n"));
}

// 日本語の文の中に、英語の文(英単語が3つ以上並ぶ所)が残っていないか
bool english_left(const std::wstring& text, std::wstring& found) {
    static const std::wregex words(LR"([A-Za-z][A-Za-z'-]+ [A-Za-z][A-Za-z'-]+ [A-Za-z][A-Za-z'-]+)");
    std::wsmatch m;
    if (!std::regex_search(text, m, words)) return false;
    found = m.str();
    return true;
}

void test_audio_kinds() {
    std::cout << "[TEST] every kind of audio glitch has a Japanese name\n";
    STUTTO_ASSERT(i18n::set_language("ja"));
    for (uint16_t id = 25; id <= 50; ++id) {
        const std::string english(stuttometer::audio_layout::glitch_detection::glitch_event_description(id));
        const std::wstring ja = i18n::generated("word.", english);
        std::wstring found;
        STUTTO_ASSERT_MSG(i18n::generated_matches("word.", english) && !english_left(ja, found) && ja != stuttometer::utf8_to_utf16(english), english);
    }
}

void test_report_text() {
    std::cout << "[TEST] detail text of every scenario\n";
    int checked = 0, failed = 0;
    for (const char* language : { "ja", "en" }) {
        STUTTO_ASSERT(i18n::set_language(language));
        const bool japanese = std::string_view(language) == "ja";
        uint32_t id = 0;
        for (const auto& source : stuttometer::test::scenario_reports()) {
            auto r = source;
            r.timestamp_utc = "2026-12-28T12:47:53.204Z";
            r.target_process = "PathOfExileSteam.exe";
            for (const auto& line : ui::report_lines(++id, r)) {
                ++checked;
                const std::wstring text = line.label + L" " + line.value;
                std::wstring found;
                const bool bad = contains(text, L"[?]") || contains(text, L"{") || contains(text, L"}") ||
                                 contains(text, L"))") || (japanese && english_left(text, found));
                if (bad) {
                    ++failed;
                    std::cerr << "  " << language << ": " << narrow(text) << "\n";
                }
            }
            const std::wstring reason = ui::detected_by(r);
            if (reason.empty() || contains(reason, L"[?]")) ++failed;
        }
    }
    std::cout << "  lines " << checked << ", failed " << failed << "\n";
    STUTTO_ASSERT(failed == 0);

    // 詳しい値がそろった時の文(作り物の場面には無い組み合わせ)
    STUTTO_ASSERT(i18n::set_language("ja"));
    stuttometer::DiagnosticReport r;
    r.timestamp_utc = "2026-12-28T12:47:53.204Z";
    r.target_process = "PathOfExileSteam.exe";
    r.trigger.target_pid = 46768;
    r.trigger.target_tid = 15012;
    r.trigger.source = stuttometer::TriggerSource::DXGI_PRESENT_STUTTER;
    r.trigger.reason = stuttometer::TriggerReason::RELATIVE_SPIKE;
    r.trigger.duration_ms = 68.4;
    r.trigger.baseline_fps = 59.9;
    r.trigger.baseline_avg_ms = 16.7;
    r.trigger.spike_ratio = 4.1;
    r.attribution = stuttometer::AttributionTag::EXTERNAL_CONTENTION;
    r.attribution_process = "amdkmdag.sys";
    r.attribution_pid = 4;
    r.event_context.classification = stuttometer::EventContextClass::GAMEPLAY;
    r.event_context.confidence = 0.92;
    std::wstring text = all_text(ui::report_lines(8, r));
    for (const wchar_t* expected : { L"PathOfExileSteam.exe(PID: 46768、TID: 15012)", L"ゲーム外の処理(amdkmdag.sys)",
                                     L"画面更新(通常より長いフレーム)", L"59.9 FPS(1フレームあたり 16.7 ms、今回は通常値の4.1倍)",
                                     L"68.40 ms(基準値: 16.67 ms、検出: 17.50 ms 以上)", L"ゲームのプレイ中(可能性 92%)" }) {
        STUTTO_ASSERT_MSG(contains(text, expected), narrow(expected) + "\n" + narrow(text));
    }
    // 名前が番号だけの時は、同じ番号を2回表示しない。名前にかっこがある時は、かっこを重ねない
    r.attribution_pid = 1234;
    r.attribution_process = "PID_1234";
    text = all_text(ui::report_lines(8, r));
    STUTTO_ASSERT_MSG(contains(text, L"ゲーム外の処理(PID: 1234)\n"), narrow(text));
    r.attribution_pid = 0;
    r.attribution_process = "Hardware / BIOS SMI Execution";
    text = all_text(ui::report_lines(8, r));
    STUTTO_ASSERT_MSG(contains(text, L"ゲーム外の処理: デバイスおよび BIOS 処理(SMI)\n"), narrow(text));
    // 対象を選択していない時
    r.target_process.clear();
    r.trigger.target_pid = 0;
    text = all_text(ui::report_lines(8, r));
    STUTTO_ASSERT_MSG(contains(text, L"PC 全体"), narrow(text));
}

// ---------------------------------------------------------------------------------------------
// アプリからのメッセージ。プログラムが書き出す文を、値を入れた形で全部並べる
// ---------------------------------------------------------------------------------------------

std::vector<std::string> log_samples() {
    std::vector<std::string> out = {
        "[WATCHER] Attached to PathOfExileSteam.exe (PID 46768)",
        "[WATCHER] Target closed - session complete (PathOfExileSteam.exe)",
        "[WARN] Hotkey Ctrl+F11 is in use by another application.",
        "[CONFIG] Notice: Configured stutter threshold (50.0 ms) is >2.0x the detected display refresh interval (16.9 ms, 59 Hz). Stutters under 50.0 ms will not be reported.",
        "[STUTTOMETER] Exception in background report writer: bad allocation",
        "[STUTTOMETER] Unknown exception in background report writer.",
        "[STUTTOMETER] Warning: Failed to write report to 'D:\\Reports\\a b.json'",
        "[CORRELATOR] Warning: Attribution calculation failed: bad allocation",
        "[ETW] Notice: Cleaned up orphaned session 'StuttometerUserSession_33036' from dead PID 33036.",
        "[ETW] Warning: Windows build is older than 19041 or unrecognized. Kernel MOF parsing may be degraded.",
        "[ETW] Warning: Microsoft-Windows-Audio GlitchDetection schema validation failed on this Windows build; disabling audio glitch ingestion.",
        "[ETW] Warning: DWM-Core SCHEDULE_GLITCH schema validation failed on this Windows build; disabling DWM glitch ingestion.",
        "[ETW] Notice: Dynamic system logger slots full; fell back to legacy NT Kernel Logger.",
        "[ETW] Warning: DXGI event 42 SyncInterval decoded as 77 (expected 0-4). Suspected layout drift; using sentinel.",
        "[ETW] Warning: DXGI event 42 UserDataLength=8 (< 12/16). Using sentinel for sync_interval/present_flags.",
        "[ETW] Warning: DxgKrnl MMIOFlip VidPnSourceId decoded as 99 (expected 0-64). Suspected offset drift in dxgkrnl_layout.hpp on this Windows build.",
        "[ETW] Warning: EventHeader.TimeStamp arrived in FILETIME domain despite RAW_TIMESTAMP; normalizing to QPC at ingestion.",
        "[ETW] Warning: Kernel-Process ProcessStart (Event 1, v4, UserDataLength=90) ImageName failed layout sanity checks. Suspected Windows manifest drift.",
        "[ETW] Warning: DWM-Core event 32 (v1, UserDataLength=12) failed SCHEDULE_GLITCH schema/plausibility checks. Event ignored (fail-closed).",
        "[ETW] Error: OpenTraceW failed for User Session (Error 5)",
        "[ETW] Error: ProcessTrace for User Session failed with code 4201",
        "[ETW] Error: OpenTraceW failed for Kernel Session (Error 5)",
        "[ETW] Error: ProcessTrace for Kernel Session failed with code 4201",
        "[ETW] Warning: DPC/ISR event opcode=66 UserDataLength=12 (< 16 bytes; 32-bit InitialTime schema unsupported, dropping).",
        "[STUTTOMETER] Error: Failed to start session worker thread: resource unavailable try again",
        "[STUTTOMETER] Warning: Failed to enable SeSystemProfilePrivilege. Kernel session may be degraded.",
        "[STUTTOMETER] Notice: Buffer capacity increased to 262,144 slots for active providers.",
        "[STUTTOMETER] Error: Failed to start ETW trace sessions.",
        "[STUTTOMETER] Error: Failed to create auto-save directory: アクセスが拒否されました。",
        "[STUTTOMETER] Warning: Cannot save to 'C:\\Users\\a b\\Documents\\Stuttometer'. Saving to 'C:\\Users\\a b\\AppData\\Local\\Stuttometer\\Reports' instead.",
        "[STUTTOMETER] Auto-saving session bundle enabled.",
        "[STUTTOMETER] Warning: Failed to open session bundle file.",
        "[STUTTOMETER] Auto-saving reports to directory enabled.",
        "[STUTTOMETER] Error: All active ETW trace consumers terminated unexpectedly.",
        "[STUTTOMETER] Error: All ETW trace consumers terminated unexpectedly.",
        "[STUTTOMETER] Warning: Failed to append report to session bundle.",
        "[STUTTOMETER] Session bundle reached the maximum file size. Continuing in file 12.",
        "[STUTTOMETER] Exception during correlation: bad allocation",
        "[STUTTOMETER] Fatal error in session worker loop: bad allocation",
        "[STUTTOMETER] Unknown fatal error in session worker loop.",
        "[STUTTOMETER] Error: Failed to start process enumeration thread: bad allocation",
        "[NDJSON] Error: fopen failed (errno=13): Permission denied",
        "[NDJSON] Error: rename failed (code=32): プロセスはファイルにアクセスできません。",
        "[NDJSON] Error: Failed to reopen file in append mode after rotation failure: D:\\Reports\\a.jsonl",
        "[NDJSON] Error: Rotation rename persistently failed for D:\\Reports\\a.jsonl; leaving file closed to prevent unbounded growth.",
        "[NDJSON] Error: Failed to reopen file after rotation: D:\\Reports\\a.jsonl",
        "[NDJSON] Error: Exception during file rotation (D:\\Reports\\a.jsonl): bad allocation",
        "[NDJSON] Error: Exception in emit_meta_line: bad allocation",
        "[NDJSON] Error: Unknown exception in emit_meta_line.",
        "[STUTTOMETER] Warning: Failed to save the PC information file.",
        "[STUTTOMETER] Measuring the communication delay with the game server.",
        "[STUTTOMETER] Warning: Cannot measure the communication delay with the game server (error 5).",
        "[STUTTOMETER] Notice: No game server connection that can be measured was found. Communication delays are not recorded.",
    };
    for (const char* provider : { "DXGI", "Audio", "DxgKrnl", "DWM-Core", "Kernel-Processor-Power", "Antimalware-Engine", "Direct3D12",
                                  "Microsoft-Windows-Kernel-Memory", "Microsoft-Windows-Kernel-Process" }) {
        out.push_back(std::string("[ETW] Warning: Failed to enable ") + provider + " provider (Error 1168)");
    }
    for (const uint32_t code : { 5u, 87u, 183u, 1450u, 1168u, 4201u }) {
        const std::string why = stuttometer::format_etw_start_error(code);
        out.push_back("[ETW] Warning: Failed to start User Trace Session (" + why + ").");
        out.push_back("[ETW] Warning: User session started but no requested providers could be enabled (" + why + ").");
        out.push_back("[ETW] Warning: Failed to start Kernel System Logger (" + why + ") and fallback NT Kernel Logger (" + why + ").");
        out.push_back("[ETW] Warning: Failed to start Kernel System Logger (" + why + ").");
    }
    return out;
}

void test_log_text() {
    std::cout << "[TEST] every log line is shown in Japanese\n";
    STUTTO_ASSERT(i18n::set_language("ja"));
    int failed = 0;
    const auto samples = log_samples();
    for (const auto& sample : samples) {
        const std::wstring wide = stuttometer::utf8_to_utf16(sample);
        const std::wstring ja = ui::log_line(wide);
        std::wstring found;
        // Windows の部品の名前と、Windows が作った理由の文は、そのまま表示する
        const bool english = english_left(ja, found) && !contains(found, L"NT Kernel Logger") && !contains(found, L"resource unavailable");
        if (!i18n::generated_matches("log.", sample) || contains(ja, L"[?]") || contains(ja, L"{") || english) {
            ++failed;
            std::cerr << "  " << sample << "\n     => " << narrow(ja) << "\n";
        }
    }
    std::cout << "  lines " << samples.size() << ", failed " << failed << "\n";
    STUTTO_ASSERT(failed == 0);
    // 知らない文は、英語のまま表示する(中身を失わない)
    STUTTO_ASSERT(ui::log_line(L"[ETW] Something new.") == L"[ETW] Something new.");

    // Windows が作った文は、この PC の文字コードで届く事がある
    STUTTO_ASSERT(ui::decode_log("plain") == L"plain");
    STUTTO_ASSERT(ui::decode_log("\xE4\xBF\x9D\xE5\xAD\x98") == L"保存");
    if (GetACP() == 932) STUTTO_ASSERT(ui::decode_log("\x95\xDB\x91\xB6") == L"保存");
    STUTTO_ASSERT(ui::decode_log("").empty());
}

// ---------------------------------------------------------------------------------------------
// 自動で保存するファイルの、1個の最大サイズと、保持するファイル数
// ---------------------------------------------------------------------------------------------

namespace fs = std::filesystem;

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::temp_directory_path() / (std::string(name) + "_" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

// フォルダの中の記録のファイルを、書いた順に並べる
std::vector<fs::path> files_in(const fs::path& dir, const std::string& extension) {
    std::vector<fs::path> out;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().extension() == extension) out.push_back(entry.path());
    }
    std::sort(out.begin(), out.end(), [](const fs::path& a, const fs::path& b) { return fs::last_write_time(a) < fs::last_write_time(b); });
    return out;
}

std::vector<nlohmann::json> lines_of(const fs::path& file) {
    std::vector<nlohmann::json> out;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) out.push_back(nlohmann::json::parse(line));
    return out;
}

void test_file_size_limit() {
    std::cout << "[TEST] each auto-saved file stays within the maximum size\n";
    const auto& reports = stuttometer::test::scenario_reports();
    constexpr size_t COUNT = 400;
    constexpr uint64_t LIMIT = 100'000;
    const nlohmann::json config = { { "window_pre_ms", 250.0 }, { "cooldown_ms", 1000.0 } };
    stuttometer::BenchmarkSummary summary{};

    for (const bool redact : { false, true }) {
        // 上限なし(元の道具と同じ形)と、上限ありで、同じ記録を書く
        const fs::path whole_dir = fresh_dir("stutto_whole");
        const fs::path split_dir = fresh_dir("stutto_split");
        stuttometer::SessionBundleWriter whole, split;
        split.set_max_file_bytes(LIMIT);
        STUTTO_ASSERT(whole.open_in_dir(whole_dir, config, redact, 1000));
        STUTTO_ASSERT(split.open_in_dir(split_dir, config, redact, 1000));
        const std::string first_name = narrow(split.path().filename().native());

        // ファイルを切り替えている間も、ほかのスレッドから「記録中」に見える
        std::atomic<bool> done{ false };
        std::atomic<int> looked_closed{ 0 };
        std::thread watcher([&] { while (!done) if (!split.is_open()) ++looked_closed; });
        bool wrote = true;
        for (size_t i = 0; i < COUNT; ++i) {
            wrote = whole.write_report(reports[i % reports.size()]) && split.write_report(reports[i % reports.size()]) && wrote;
        }
        done = true;
        watcher.join();
        const uint32_t parts = split.part();
        STUTTO_ASSERT(wrote && looked_closed == 0);
        STUTTO_ASSERT(whole.write_summary(summary) && split.write_summary(summary));
        STUTTO_ASSERT(split.part() == parts); // まとめのために、新しいファイルを作らない
        whole.close();
        split.close();
        STUTTO_ASSERT(!split.is_open() && !split.write_report(reports[0]));

        const auto whole_files = files_in(whole_dir, ".jsonl");
        const auto split_files = files_in(split_dir, ".jsonl");
        STUTTO_ASSERT(whole_files.size() == 1);
        STUTTO_ASSERT(split_files.size() == parts && parts > 5);

        auto expected = lines_of(whole_files[0]);
        STUTTO_ASSERT(expected.size() == COUNT + 2);
        STUTTO_ASSERT(!expected[0].contains("part") && !expected[0].contains("continued_from"));
        std::vector<nlohmann::json> joined;
        uint64_t smallest = LIMIT, largest = 0;
        for (size_t i = 0; i < split_files.size(); ++i) {
            const uint64_t size = fs::file_size(split_files[i]);
            largest = (std::max)(largest, size);
            if (i + 1 < split_files.size()) smallest = (std::min)(smallest, size);
            const std::string name = narrow(split_files[i].filename().native());
            const auto lines = lines_of(split_files[i]);
            const auto& header = lines.at(0);
            STUTTO_ASSERT(header["type"] == "header" && header["config_snapshot"] == expected[0]["config_snapshot"] && header["redacted"] == redact);
            if (i == 0) {
                STUTTO_ASSERT(name == first_name && !header.contains("part") && !header.contains("continued_from"));
            } else {
                STUTTO_ASSERT(name == first_name.substr(0, first_name.size() - 6) + "_part" + std::to_string(i + 1) + ".jsonl");
                STUTTO_ASSERT(header["part"] == i + 1 && header["continued_from"] == first_name);
            }
            STUTTO_ASSERT(lines.size() > 1); // 見出しだけのファイルは作らない
            joined.insert(joined.end(), lines.begin() + 1, lines.end());
        }
        // 全部をつなぐと、上限なしの1個のファイルと同じ(抜け・重複・順番の違いが無い。伏せた番号も同じ)
        expected.erase(expected.begin());
        STUTTO_ASSERT(joined == expected);
        STUTTO_ASSERT(joined.back()["type"] == "summary");
        std::cout << "  files " << split_files.size() << ", largest " << largest << " / " << LIMIT << ", smallest " << smallest << "\n";
        STUTTO_ASSERT(largest <= LIMIT && smallest > LIMIT / 2);
        fs::remove_all(whole_dir);
        fs::remove_all(split_dir);
    }
}

// 記録に、ユーザー名とファイルの場所を入れない(自動の保存・手動の保存・コピー・画面の文の全部)
void test_no_personal_info() {
    std::cout << "[TEST] records contain no user name and no file location\n";
    static const std::regex place(R"([A-Za-z]:[\\/](?!/)|\\Device\\|\\\?\?\\|[\\/]Users[\\/])", std::regex::icase);
    const auto personal = [](const std::string& text) {
        return std::regex_search(text, place) || text.find("Yamada") != std::string::npos || text.find("山田") != std::string::npos;
    };
    // この調べ方で見つかる事と、場所ではない物を間違えない事
    for (const char* found : { "C:/Users/x", R"("C:\\Games\\x")", R"(\Device\HarddiskVolume3\a.bin)", R"(\??\C:\a.exe)", "Yamada", "山田" }) STUTTO_ASSERT_MSG(personal(found), found);
    for (const char* other : { "https://example.com/", "12:47:53", "PathOfExileSteam.exe", "DPC/ISR", "TID: 15012" }) STUTTO_ASSERT_MSG(!personal(other), other);

    stuttometer::GuiConfig config;
    config.output_dir = L"C:\\Users\\山田 Yamada\\Documents\\Stuttometer";
    config.target_process_name = "PathOfExileSteam.exe";
    STUTTO_ASSERT(personal(stuttometer::serialize_gui_settings_to_json(config, 0, 0, false).dump())); // 設定ファイルには、保存先を書く
    const nlohmann::json recorded = stuttometer::record_config_snapshot(config, 16.7, 16.6);
    const nlohmann::json exported = stuttometer::export_config_snapshot(config);
    STUTTO_ASSERT(!personal(recorded.dump()) && !personal(exported.dump()));
    STUTTO_ASSERT(recorded.size() == 7 && recorded.at("target_process") == "PathOfExileSteam.exe" && recorded.at("present_threshold_ms") == 16.7);
    STUTTO_ASSERT(!exported.contains("auto_save_dir") && exported.contains("provider_tier"));

    const auto& reports = stuttometer::test::scenario_reports();
    stuttometer::SessionBenchmark benchmark(10'000'000);
    int scans = 0;
    for (const auto& r : reports) {
        benchmark.ingest_report(r);
        STUTTO_ASSERT(!personal(stuttometer::JsonReporter{}.to_json_string(r)));
        for (const char* language : { "ja", "en" }) {
            STUTTO_ASSERT(i18n::set_language(language));
            STUTTO_ASSERT(!personal(narrow(all_text(ui::report_lines(1, r)))));
        }
        // ウイルス対策ソフトが調べていた事と、かかった時間は残る
        for (const auto& d : r.diagnoses) for (const auto& e : d.evidence) {
            if (e.event_type == "ANTIMALWARE_SCAN") { ++scans; STUTTO_ASSERT_MSG(std::regex_match(e.extra_info, std::regex(R"(Real-time scan \(\d+ms\))")), e.extra_info); }
        }
    }
    STUTTO_ASSERT(scans > 0);
    const auto summary = benchmark.get_summary();
    STUTTO_ASSERT(!personal(summary.to_markdown()));

    const fs::path dir = fresh_dir("stutto_personal");
    stuttometer::SessionBundleWriter writer;
    writer.set_max_file_bytes(100'000);
    STUTTO_ASSERT(writer.open_in_dir(dir, recorded, false, 1000));
    for (const auto& r : reports) STUTTO_ASSERT(writer.write_report(r));
    STUTTO_ASSERT(writer.write_summary(summary));
    writer.close();
    const auto files = files_in(dir, ".jsonl");
    STUTTO_ASSERT(files.size() > 1);
    for (const auto& file : files) {
        for (const auto& line : lines_of(file)) STUTTO_ASSERT(!personal(line.dump()));
    }
    fs::remove_all(dir);

    std::string bundle;
    STUTTO_ASSERT(stuttometer::SessionBundleExporter::export_session_string(bundle, reports, summary, false, nullptr, &exported, nullptr));
    STUTTO_ASSERT(bundle.size() > 10'000);
    for (std::istringstream in(bundle); std::getline(in, bundle);) STUTTO_ASSERT(!personal(bundle));
}

void test_kept_files() {
    std::cout << "[TEST] only the chosen number of files is kept\n";
    const auto& reports = stuttometer::test::scenario_reports();
    constexpr uint64_t LIMIT = 60'000;
    {
        const fs::path dir = fresh_dir("stutto_keep");
        { std::ofstream(dir / "memo.jsonl") << "{}\n"; } // 利用者が置いた、名前の違うファイルには触らない
        stuttometer::SessionBundleWriter writer;
        writer.set_max_file_bytes(LIMIT);
        STUTTO_ASSERT(writer.open_in_dir(dir, {}, false, 3));
        size_t most = 0;
        for (size_t i = 0; i < 300; ++i) {
            STUTTO_ASSERT(writer.write_report(reports[i % reports.size()]));
            most = (std::max)(most, files_in(dir, ".jsonl").size());
        }
        const uint32_t last = writer.part();
        writer.close();
        STUTTO_ASSERT(last > 5 && most == 4 && fs::exists(dir / "memo.jsonl"));
        uint64_t total = 0;
        std::vector<uint32_t> parts;
        for (const auto& file : files_in(dir, ".jsonl")) {
            if (file.filename() == "memo.jsonl") continue;
            total += fs::file_size(file);
            parts.push_back(lines_of(file).at(0).value("part", 1u));
        }
        STUTTO_ASSERT((parts == std::vector<uint32_t>{ last - 2, last - 1, last })); // 新しい3個が残る
        STUTTO_ASSERT(total <= LIMIT * 3);

        // 次の記録を始めた時も、合わせて3個まで
        stuttometer::SessionBundleWriter next;
        STUTTO_ASSERT(next.open_in_dir(dir, {}, false, 3));
        next.close();
        STUTTO_ASSERT(files_in(dir, ".jsonl").size() == 4);
        fs::remove_all(dir);
    }
    {
        // 続きのファイルを作成できない時は、失敗を返し、作成できるようになったら続ける
        const fs::path dir = fresh_dir("stutto_blocked");
        stuttometer::SessionBundleWriter writer;
        writer.set_max_file_bytes(LIMIT);
        STUTTO_ASSERT(writer.open_in_dir(dir, {}, false, 100));
        const fs::path first = writer.path();
        const fs::path blocked = dir / (first.stem().string() + "_part2.jsonl");
        fs::create_directories(blocked);
        size_t saved = 0;
        while (writer.write_report(reports[saved % reports.size()])) ++saved;
        STUTTO_ASSERT(saved > 3 && saved < 100 && writer.is_open() && writer.part() == 1);
        STUTTO_ASSERT(!writer.write_report(reports[0]) && writer.is_open());
        fs::remove(blocked);
        STUTTO_ASSERT(writer.write_report(reports[0]) && writer.part() == 2);
        writer.close();
        STUTTO_ASSERT(lines_of(first).size() == saved + 1 && lines_of(blocked).size() == 2);
        fs::remove_all(dir);
    }
    {
        // カクつき1件ごとに保存する時
        const fs::path dir = fresh_dir("stutto_each");
        stuttometer::JsonReporter reporter;
        for (uint32_t i = 0; i < 12; ++i) {
            stuttometer::session_helpers::save_per_trigger_reports(reports[i], dir, i, 1000 + i, false, reporter, "", nullptr, 5);
        }
        const auto json_files = files_in(dir, ".json");
        STUTTO_ASSERT(json_files.size() == 5 && files_in(dir, ".csv").size() == 5);
        STUTTO_ASSERT(json_files.back().filename() == "stutto_report_12_1011.json");
        fs::remove_all(dir);
    }
}

// ---------------------------------------------------------------------------------------------
// 記録の保存先
// ---------------------------------------------------------------------------------------------

// フォルダの中に、ファイルとフォルダを作れないようにする(ランサムウェア対策で保護されたフォルダの代わり)。終わる時に元に戻す
class NoWriting {
public:
    explicit NoWriting(const fs::path& dir) : dir_(dir.native()) {
        BYTE everyone[SECURITY_MAX_SID_SIZE];
        DWORD size = sizeof(everyone);
        STUTTO_ASSERT(CreateWellKnownSid(WinWorldSid, nullptr, everyone, &size));
        STUTTO_ASSERT(GetNamedSecurityInfoW(dir_.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &before_, nullptr, &descriptor_) == ERROR_SUCCESS);
        EXPLICIT_ACCESSW deny{};
        deny.grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY;
        deny.grfAccessMode = DENY_ACCESS;
        deny.grfInheritance = NO_INHERITANCE;
        deny.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        deny.Trustee.ptstrName = reinterpret_cast<LPWSTR>(everyone);
        PACL list = nullptr;
        STUTTO_ASSERT(SetEntriesInAclW(1, &deny, before_, &list) == ERROR_SUCCESS);
        const DWORD result = SetNamedSecurityInfoW(dir_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, list, nullptr);
        LocalFree(list);
        STUTTO_ASSERT(result == ERROR_SUCCESS);
    }
    ~NoWriting() {
        SetNamedSecurityInfoW(dir_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, before_, nullptr);
        LocalFree(descriptor_);
    }
    NoWriting(const NoWriting&) = delete;
    NoWriting& operator=(const NoWriting&) = delete;

private:
    std::wstring dir_;
    PSECURITY_DESCRIPTOR descriptor_{nullptr};
    PACL before_{nullptr};
};

// ほかのアプリ(OneDrive や AI)が、ファイルを読めるか
bool others_can_read(const fs::path& file) {
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

void test_save_dir() {
    std::cout << "[TEST] recordings are never lost when the save folder cannot be used\n";
    using stuttometer::can_write_to;
    using stuttometer::choose_save_dir;
    const fs::path root = fresh_dir("stutto_save_dir");
    const fs::path spare = root / L"予備" / L"Reports";

    // 調べるだけでは、何も残らない
    STUTTO_ASSERT(can_write_to(root) && can_write_to(root / L"まだ無い" / L"Stuttometer"));
    STUTTO_ASSERT(fs::is_empty(root));
    STUTTO_ASSERT(!can_write_to({}));
    for (wchar_t drive = L'Z'; drive > L'C'; --drive) { // 外したドライブ
        const std::wstring name{ drive, L':', L'\\' };
        if (GetDriveTypeW(name.c_str()) != DRIVE_NO_ROOT_DIR) continue;
        STUTTO_ASSERT(!can_write_to(name + L"Stuttometer"));
        STUTTO_ASSERT(choose_save_dir(name + L"Stuttometer", spare) == spare && fs::is_empty(spare));
        break;
    }

    // 使えるフォルダは、そのまま使う(無い時は作る)
    const fs::path good = root / L"ドキュメント" / L"Stuttometer";
    STUTTO_ASSERT(choose_save_dir(good, spare) == good && fs::is_empty(good));

    // 書き込めないフォルダ
    const fs::path guarded = root / L"保護";
    fs::create_directories(guarded / L"Stuttometer");
    {
        const NoWriting lock(guarded);
        const NoWriting lock_inner(guarded / L"Stuttometer");
        STUTTO_ASSERT(!can_write_to(guarded) && !can_write_to(guarded / L"別の名前") && !can_write_to(guarded / L"Stuttometer"));
        STUTTO_ASSERT(choose_save_dir(guarded / L"Stuttometer", spare) == spare);
        STUTTO_ASSERT(choose_save_dir(guarded / L"別の名前", spare) == spare && !fs::exists(guarded / L"別の名前"));
        STUTTO_ASSERT(choose_save_dir(guarded, guarded / L"別の名前") == guarded); // どちらも使えない時は、選択した場所のまま(エラーを知らせる)
    }
    STUTTO_ASSERT(choose_save_dir(guarded / L"Stuttometer", spare) == guarded / L"Stuttometer");

    // 途中に、同じ名前のファイルがある時
    const fs::path file = root / L"ファイル";
    { std::ofstream(file) << "x"; }
    STUTTO_ASSERT(!can_write_to(file) && !can_write_to(file / L"Stuttometer"));
    STUTTO_ASSERT(choose_save_dir(file / L"Stuttometer", spare) == spare);

    // 同期されるフォルダか
    STUTTO_ASSERT(!stuttometer::is_cloud_synced(root) && !stuttometer::is_cloud_synced({}) && !stuttometer::is_cloud_synced(root / L"まだ無い"));
    wchar_t cloud[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"OneDrive", cloud, MAX_PATH) > 0) { // OneDrive を使っている PC で動かした時だけ(読むだけ)
        std::cout << "  OneDrive folder: synced=" << stuttometer::is_cloud_synced(cloud) << ", new folder in it: synced="
                  << stuttometer::is_cloud_synced(fs::path(cloud) / L"stutto_no_such_folder") << "\n";
    }

    // 書いている間、ほかのアプリから開けないようにするか
    const auto& reports = stuttometer::test::scenario_reports();
    for (const bool exclusive : { false, true }) {
        const fs::path dir = root / (exclusive ? L"同期する" : L"同期しない");
        stuttometer::SessionBundleWriter writer;
        writer.set_max_file_bytes(60'000);
        writer.set_exclusive(exclusive);
        STUTTO_ASSERT(writer.open_in_dir(dir, {}, false, 100));
        const fs::path first = writer.path();
        STUTTO_ASSERT(writer.write_report(reports[0]) && others_can_read(first) == !exclusive);
        for (size_t i = 1; writer.part() == 1; ++i) STUTTO_ASSERT(writer.write_report(reports[i % reports.size()]));
        const fs::path second = writer.path();
        STUTTO_ASSERT(second != first && others_can_read(first) && others_can_read(second) == !exclusive);
        writer.close();
        STUTTO_ASSERT(others_can_read(second) && lines_of(second).size() == 2);
    }
    fs::remove_all(root);
}

// ---------------------------------------------------------------------------------------------
// PC とゲームの設定の情報
// ---------------------------------------------------------------------------------------------

// Path of Exile の設定ファイルの代わり(名前と番号は作り物)
constexpr std::string_view POE_SETTINGS =
    "\xEF\xBB\xBF[LOGIN]\r\naccount_name=SecretAccount#1234\r\nlast_character=SecretHero\r\n"
    "[DISPLAY]\r\nvsync_mode=Adaptive\r\nadapter_name(DirectX12)=AMD Radeon RX 7800 XT(#0)\r\ndisplay_uid=12345678\r\nframerate_limit=60 \r\n"
    "[GENERAL]\r\nengine_multithreading_mode=enabled\r\nstreamer_name=SecretHero\r\n"
    "[NETWORKING]\r\nnetworking_type=lockstep\r\nlast_gateway=secret-gateway\r\n"
    "[UI]\r\nchat_name=SecretHero\r\nresolution=1\r\n";

// この PC の IP アドレスと、機器の番号(MAC アドレス)
std::vector<std::wstring> addresses_of_this_pc() {
    std::vector<std::wstring> out;
    ULONG size = 64 * 1024;
    std::vector<uint64_t> buffer(size / 8);
    auto* first = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, first, &size) != ERROR_SUCCESS) return out;
    const auto add = [&out](const SOCKET_ADDRESS& address) {
        if (address.lpSockaddr->sa_family == AF_INET) {
            const auto* b = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in*>(address.lpSockaddr)->sin_addr);
            std::wstring text = std::to_wstring(b[0]) + L"." + std::to_wstring(b[1]) + L"." + std::to_wstring(b[2]) + L"." + std::to_wstring(b[3]);
            if (text != L"127.0.0.1") out.push_back(std::move(text));
        } else if (address.lpSockaddr->sa_family == AF_INET6) {
            const auto* b = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in6*>(address.lpSockaddr)->sin6_addr);
            wchar_t text[16]{};
            swprintf_s(text, L"%x:%x", (b[0] << 8) | b[1], (b[2] << 8) | b[3]);
            if (b[0] != 0) out.push_back(text);
        }
    };
    for (const auto* a = first; a; a = a->Next) {
        for (const auto* u = a->FirstUnicastAddress; u; u = u->Next) add(u->Address);
        for (const auto* g = a->FirstGatewayAddress; g; g = g->Next) add(g->Address);
        if (a->PhysicalAddressLength == 6) {
            for (const wchar_t* format : { L"%02X-%02X-%02X", L"%02X:%02X:%02X" }) {
                wchar_t text[16]{};
                swprintf_s(text, format, a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
                out.push_back(text);
            }
        }
    }
    return out;
}

std::wstring small_letters(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

// 今いる地域の時刻を、ファイルの時刻と同じ数え方にする
uint64_t local_ticks(WORD year, WORD month, WORD day, WORD hour, WORD minute, WORD second) {
    const SYSTEMTIME local{ year, month, 0, day, hour, minute, second, 0 };
    SYSTEMTIME utc{};
    FILETIME time{};
    STUTTO_ASSERT(TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) && SystemTimeToFileTime(&utc, &time));
    return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

uint64_t ticks_of(const fs::path& file) { return static_cast<uint64_t>(fs::last_write_time(file).time_since_epoch().count()); }
uint64_t ticks_now() { return static_cast<uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count()); }

void test_pc_info() {
    std::cout << "[TEST] the PC information file has no names, addresses or accounts\n";
    using stuttometer::PcInfo;
    using stuttometer::PoeGame;

    // ゲームの設定ファイルから、決めた項目だけを取り出す
    const auto picked = stuttometer::pick_poe_settings(POE_SETTINGS);
    STUTTO_ASSERT((picked == std::vector<std::string>{ "adapter_name(DirectX12)=AMD Radeon RX 7800 XT(#0)", "engine_multithreading_mode=enabled",
                                                       "framerate_limit=60", "networking_type=lockstep", "vsync_mode=Adaptive" }));
    STUTTO_ASSERT(stuttometer::pick_poe_settings("").empty() && stuttometer::pick_poe_settings("account_name=Secret\n[LOGIN]\nvsync_mode=1").empty());
    STUTTO_ASSERT(stuttometer::pick_poe_settings("[DISPLAY]\nlong=" + std::string(300, 'a') + "\nshort=1").size() == 1);

    // どちらのゲームか
    const auto game = [](const wchar_t* exe) { return stuttometer::poe_game_from_exe(exe); };
    STUTTO_ASSERT(game(L"D:\\SteamLibrary\\steamapps\\common\\Path of Exile 2\\PathOfExileSteam.exe") == PoeGame::Poe2);
    STUTTO_ASSERT(game(L"C:\\Program Files (x86)\\Grinding Gear Games\\Path of Exile 2\\PathOfExile.exe") == PoeGame::Poe2);
    STUTTO_ASSERT(game(L"D:\\SteamLibrary\\steamapps\\common\\Path of Exile\\PathOfExileSteam.exe") == PoeGame::Poe1);
    STUTTO_ASSERT(game(L"D:\\Games\\PathOfExile_x64.exe") == PoeGame::Unsure && game(L"") == PoeGame::Unsure);
    STUTTO_ASSERT(game(L"D:\\Path of Exile 2\\other.exe") == PoeGame::NotPoe);

    STUTTO_ASSERT(stuttometer::nvidia_driver_number(L"NVIDIA GeForce RTX 5070", L"32.0.15.6094") == L"560.94");
    STUTTO_ASSERT(stuttometer::nvidia_driver_number(L"AMD Radeon RX 7800 XT", L"32.0.15.6094").empty());
    STUTTO_ASSERT(stuttometer::nvidia_driver_number(L"NVIDIA GeForce RTX 5070", L"1.2").empty());

    // この PC の情報と、ノート PC などの、この PC には無い組み合わせ
    const auto started = std::chrono::steady_clock::now();
    const PcInfo here = stuttometer::collect_pc_info({});
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    STUTTO_ASSERT(!here.windows.empty() && !here.cpu.empty() && here.cores > 0 && here.threads >= here.cores && here.memory_bytes > (1ull << 30) && !here.disks.empty());
    PcInfo other;
    other.windows = L"Windows 11 Pro 25H2";
    other.cpu = L"Intel(R) Core(TM) Ultra 7 155H";
    other.gpus = { { L"NVIDIA GeForce RTX 4060 Laptop GPU", 8ull << 30, L"560.94 / 32.0.15.6094", L"2026-08-20" }, { L"Intel(R) Arc(TM) Graphics", 0, L"", L"" } };
    other.memory_bytes = 24ull << 30;
    other.memory_modules = { { 16ull << 30, 5600, L"DDR5" }, { 8ull << 30, 5600, L"DDR5" } };
    other.disks = { { L"", L"SSD", L"NVMe", 1'000'204'886'016, { { L'C', 123'456'789'012 }, { L'D', 5'000'000'000 } }, true, true } };
    other.monitors = { { L"", 2560, 1600, 239.99, std::nullopt, true } };
    other.power_plan = L"バランス";
    other.on_battery = true;
    other.links = { { PcInfo::LinkKind::WiFi, 1'201'000'000, 960'700'000 }, { PcInfo::LinkKind::Mobile, 0, 0 } };
    other.games = { { L"Path of Exile 2", {}, local_ticks(2026, 12, 29, 15, 0, 7), picked }, { L"Path of Exile", {}, 0, {} } }; // 後の方は、まだファイルが無い

    wchar_t pc_name[256]{}, user_name[256]{};
    DWORD pc_size = 256, user_size = 256;
    STUTTO_ASSERT(GetComputerNameW(pc_name, &pc_size) && GetUserNameW(user_name, &user_size));
    std::vector<std::wstring> secrets = { pc_name, user_name, L":\\users", L"account_name", L"last_character", L"secret", L"gateway" };
    for (const auto& address : addresses_of_this_pc()) secrets.push_back(address);
    STUTTO_ASSERT(secrets.size() > 8);

    for (const char* language : { "ja", "en" }) {
        STUTTO_ASSERT(i18n::set_language(language));
        const bool japanese = std::string_view(language) == "ja";
        const std::wstring mine = stuttometer::pc_info_text(here, L"2026-12-29 15:50");
        std::wstring both = mine;
        for (const auto mode : { PcInfo::PowerMode::Unknown, PcInfo::PowerMode::Efficiency, PcInfo::PowerMode::Balanced, PcInfo::PowerMode::Better, PcInfo::PowerMode::Best }) {
            other.power_mode = mode;
            const std::wstring text = stuttometer::pc_info_text(other, L"2026-12-29 15:50");
            if (mode == PcInfo::PowerMode::Best) std::cout << narrow(text) << "\n";
            both += text;
        }
        both += stuttometer::pc_info_text(PcInfo{}, L"2026-12-29 15:50"); // 何も分からなかった時も、文が壊れない
        const std::wstring lowered = small_letters(both);
        for (const auto& secret : secrets) {
            STUTTO_ASSERT_MSG(!contains(lowered, small_letters(secret)), "found: " + narrow(secret)); // 見つかった時だけ表示する
        }
        std::wstring found;
        for (const wchar_t* broken : { L"[?]", L"{", L"}", L"()", L": \n", L"、、", L", ," }) STUTTO_ASSERT_MSG(!contains(both, broken), narrow(broken) + "\n" + narrow(both));
        STUTTO_ASSERT(contains(both, L"framerate_limit=60\n") && contains(both, L"2560") && contains(both, L"560.94 / 32.0.15.6094") && contains(both, L"2026-12-29 15:00"));
        const std::wstring one_game = stuttometer::pc_info_text(other, L"2026-12-29 15:50"); // まだファイルが無いゲームの見出しは書かない
        STUTTO_ASSERT(one_game.find(tr("pcinfo.game_note")) != std::wstring::npos && one_game.find(tr("pcinfo.game_note")) == one_game.rfind(tr("pcinfo.game_note")));
        STUTTO_ASSERT(!contains(both, tr("pcinfo.changes_heading"))); // 変わった設定が無い時は、一覧を表示しない
        if (japanese) std::cout << narrow(mine) << "\n";
    }
    STUTTO_ASSERT(i18n::set_language("ja"));
    std::cout << "  took " << took << " ms\n";
    STUTTO_ASSERT(took < 3000);

    // 保存する形(先頭の印・Windows の改行)。書き直すと、前の中身は残らない
    const fs::path dir = fresh_dir("stutto_pc_info") / L"まだ無い";
    STUTTO_ASSERT(stuttometer::save_pc_info(dir, std::wstring(500, L'あ')) && stuttometer::save_pc_info(dir, L"一行目\n二行目\n"));
    std::ifstream in(dir / stuttometer::PC_INFO_FILE_NAME, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    STUTTO_ASSERT(bytes == "\xEF\xBB\xBF" + narrow(L"一行目\r\n二行目\r\n"));
    STUTTO_ASSERT(!stuttometer::save_pc_info({}, L"x"));
    {
        const NoWriting lock(dir.parent_path());
        STUTTO_ASSERT(!stuttometer::save_pc_info(dir.parent_path() / L"書き込めない", L"x"));
    }
    fs::remove_all(dir.parent_path());

    // 動いているアプリの場所
    std::vector<wchar_t> self(32768);
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    STUTTO_ASSERT(stuttometer::process_exe_path(GetCurrentProcessId()) == fs::path(std::wstring(self.data(), self.size())));
    STUTTO_ASSERT(stuttometer::process_exe_path(0).empty() && stuttometer::process_exe_path(4).empty());
}

// 記録の途中で変わった設定を、時刻と、変わる前後の値で残すか
void test_pc_info_changes() {
    std::cout << "[TEST] settings changed while recording are kept with the time and both values\n";
    using stuttometer::PcInfo;
    using stuttometer::PcInfoHistory;
    constexpr uint64_t SECOND = 10'000'000;
    using Lines = std::vector<std::wstring>;
    const auto changes_after = [](const PcInfoHistory& history, size_t from) {
        Lines out;
        for (size_t i = from; i < history.changes().size(); ++i) {
            const auto& c = history.changes()[i];
            out.push_back(c.name + L"|" + c.before + L"|" + c.after);
        }
        return out;
    };
    const auto joined = [](const Lines& lines) {
        std::string out;
        for (const auto& line : lines) out += "\n    " + narrow(line);
        return out;
    };
    STUTTO_ASSERT(i18n::set_language("ja"));

    // PC の側(作り物の値)
    PcInfo now;
    now.power_plan = L"バランス";
    now.power_mode = PcInfo::PowerMode::Balanced;
    now.on_battery = false;
    now.links = { { PcInfo::LinkKind::Wired, 2'500'000'000, 2'500'000'000 }, { PcInfo::LinkKind::WiFi, 1'201'000'000, 1'201'000'000 } };
    now.monitors = { { L"画面A", 2560, 1440, 119.88, false, true }, { L"画面B", 1920, 1080, 144.0, std::nullopt, false } };
    now.disks = { { L"D1", L"SSD", L"NVMe", 1'000'000'000'000, { { L'C', 500'000'000'000 } }, true, false } };
    const uint64_t start = local_ticks(2026, 12, 29, 10, 0, 0);
    PcInfoHistory pc;
    STUTTO_ASSERT(!pc.update(now, start) && pc.changes().empty() && !contains(pc.text(), tr("pcinfo.changes_heading"))); // 初めて調べた時は、変更ではない
    now.links[1] = { PcInfo::LinkKind::WiFi, 866'000'000, 780'000'000 }; // 使っている間に自然に変わる物は、変更に数えない
    now.disks[0].drives[0].free_bytes = 400'000'000'000;
    now.disks[0].has_game = true;
    STUTTO_ASSERT(!pc.update(now, start + SECOND) && pc.changes().empty() && contains(pc.text(), L"866 Mbps") && contains(pc.text(), L"400 GB"));
    now.power_plan = L"高パフォーマンス";
    now.power_mode = PcInfo::PowerMode::Unknown;
    now.on_battery = true;
    now.links.erase(now.links.begin());
    now.monitors[0].refresh_hz = 120.0;
    now.monitors[0].hdr = true;
    STUTTO_ASSERT(pc.update(now, start + 62 * SECOND));
    const std::wstring screen = std::wstring(tr("pcinfo.monitor")) + L"|画面A(" + trf("pcinfo.resolution", { { "width", 2560 }, { "height", 1440 } }) + L"、";
    const std::wstring main_monitor = std::wstring(L"、") + tr("pcinfo.main_monitor") + L")";
    Lines expected = {
        screen + L"119.88 Hz、" + tr("pcinfo.hdr_off") + main_monitor + screen.substr(screen.find(L'|')) + L"120 Hz、" + tr("pcinfo.hdr_on") + main_monitor,
        std::wstring(tr("pcinfo.power_plan")) + L"|バランス|高パフォーマンス",
        std::wstring(tr("pcinfo.power_mode")) + L"|" + tr("pcinfo.mode_balanced") + L"|",
        std::wstring(tr("pcinfo.power_source")) + L"|" + tr("pcinfo.outlet") + L"|" + tr("pcinfo.battery"),
        std::wstring(tr("pcinfo.network")) + L"|" + tr("pcinfo.wired") + L"(2.5 Gbps)|",
    };
    STUTTO_ASSERT_MSG(changes_after(pc, 0) == expected, joined(changes_after(pc, 0)) + "\n  expected" + joined(expected));
    STUTTO_ASSERT(!pc.update(now, start + 70 * SECOND) && pc.changes().size() == 5);
    now.monitors.pop_back(); // 停止した時に初めて分かった物は、時刻が分からない。残った画面は、変わっていない
    STUTTO_ASSERT(pc.update(now, 0) && pc.changes().size() == 6 && pc.changes().back().time == 0 && pc.changes().back().before.starts_with(L"画面B(") && pc.changes().back().after.empty());
    for (const char* language : { "ja", "en" }) {
        STUTTO_ASSERT(i18n::set_language(language));
        const std::wstring text = pc.text();
        STUTTO_ASSERT_MSG(contains(text, tr("pcinfo.changes_heading")) && contains(text, tr("pcinfo.changes_note")) && contains(text, L"2026-12-29 10:01:02 ") &&
                          contains(text, tr("pcinfo.time_unknown")) && contains(text, std::wstring(L" → ") + tr("pcinfo.none") + L"\n"), narrow(text));
        for (const wchar_t* broken : { L"[?]", L"{", L"}", L"()", L": \n" }) STUTTO_ASSERT_MSG(!contains(text, broken), narrow(broken) + "\n" + narrow(text));
        std::cout << narrow(text) << "\n";
    }
    STUTTO_ASSERT(i18n::set_language("ja"));
    for (int i = 0; i < 300; ++i) { // 多い時は、新しい物を残す
        now.power_plan = L"プラン" + std::to_wstring(i);
        STUTTO_ASSERT(pc.update(now, start + 100 * SECOND));
    }
    STUTTO_ASSERT(pc.changes().size() == PcInfoHistory::MAX_CHANGES && pc.changes().back().after == L"プラン299" && pc.changes().front().after == L"プラン100");

    // ゲームの設定ファイル(作り物)
    const fs::path dir = fresh_dir("stutto_pc_info_changes");
    const fs::path file = dir / L"poe2_production_Config.ini";
    const auto with = [](std::vector<std::pair<std::string_view, std::string_view>> replaced) {
        std::string text(POE_SETTINGS);
        for (const auto& [from, to] : replaced) text.replace(text.find(from), from.size(), to);
        return text;
    };
    const auto write = [&file](const std::string& text, int seconds_ago) {
        { std::ofstream(file, std::ios::binary | std::ios::trunc) << text; }
        fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::seconds(seconds_ago));
    };
    PcInfo first = stuttometer::collect_pc_info({});
    first.games = { { L"Path of Exile 2", file, 0, {} } };
    PcInfoHistory game;
    game.update(std::move(first), ticks_now() - 3600 * SECOND); // 1時間前に記録を始めた事にする
    STUTTO_ASSERT(!game.read_changing(false)); // まだファイルが無い
    write(with({}), 100);
    STUTTO_ASSERT(!game.read_changing(false) && game.changes().empty() && game.info().games[0].lines.size() == 5); // 初めて読めた時は、変更ではない
    write(with({ { "=Adaptive", "=Off" }, { "limit=60", "limit=120" } }), 30);
    STUTTO_ASSERT(game.read_changing(false));
    expected = { L"Path of Exile 2 framerate_limit|60|120", L"Path of Exile 2 vsync_mode|Adaptive|Off" };
    STUTTO_ASSERT_MSG(changes_after(game, 0) == expected, joined(changes_after(game, 0)));
    STUTTO_ASSERT(game.changes()[0].time == ticks_of(file) && game.changes()[1].time == ticks_of(file)); // ゲームが保存した時刻
    const std::wstring text = game.text();
    std::cout << narrow(text.substr(text.find(tr("pcinfo.changes_heading")))) << "\n";
    STUTTO_ASSERT(text.find(L"60 → 120") < text.find(L"framerate_limit=120") && !contains(text, L"framerate_limit=60")); // 一覧が先。ほかの行には、一番新しい値

    // 変わっていない・入れない項目だけが変わった時は、残さない
    write(with({ { "=Adaptive", "=Off" }, { "limit=60", "limit=120" }, { "SecretAccount", "OtherAccount" }, { "secret-gateway", "other-gateway" } }), 20);
    STUTTO_ASSERT(!game.read_changing(false) && game.changes().size() == 2 && game.info().games[0].saved == ticks_of(file));
    // 項目が増えた時・無くなった時
    write(with({ { "=Adaptive", "=Off" }, { "limit=60", "limit=120" }, { "networking_type=lockstep\r\n", "" }, { "[GENERAL]", "sharpness=5\r\n[GENERAL]" } }), 10);
    STUTTO_ASSERT(game.read_changing(false));
    expected = { L"Path of Exile 2 networking_type|lockstep|", L"Path of Exile 2 sharpness||5" };
    STUTTO_ASSERT_MSG(changes_after(game, 2) == expected, joined(changes_after(game, 2)));
    // 記録を始めるより前に保存した、古いファイルに入れ替えた時は、調べた時刻にする
    write(with({}), 7200);
    STUTTO_ASSERT(game.read_changing(false) && game.changes().size() == 8 && ticks_now() - game.changes().back().time < 5 * SECOND);

    // ゲームが書いている途中の時は、書き終わるまで待つ
    const std::string whole = with({ { "limit=60", "limit=144" } });
    write(whole.substr(0, 120), 0);
    std::thread writer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        write(whole, 0);
    });
    const bool found = game.read_changing(false);
    writer.join();
    expected = { L"Path of Exile 2 framerate_limit|60|144" };
    STUTTO_ASSERT_MSG(found && changes_after(game, 8) == expected, joined(changes_after(game, 8)));
    // 開けない時・無くなった時は、前の値のまま残す。開ける時に、調べ直す
    write(with({}), 2);
    const HANDLE alone = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr); // 調べた後なので、ゲームは1人占めの形でも開ける
    STUTTO_ASSERT(alone != INVALID_HANDLE_VALUE && !game.read_changing(false) && game.changes().size() == 9);
    CloseHandle(alone);
    STUTTO_ASSERT(game.read_changing(false) && game.changes().size() == 10 && game.changes().back().after == L"60");
    fs::remove(file);
    STUTTO_ASSERT(!game.read_changing(false) && game.info().games[0].lines.size() == 5);
    const std::wstring lowered = small_letters(game.text());
    for (const wchar_t* secret : { L"secret", L"otheraccount", L"gateway" }) STUTTO_ASSERT(!contains(lowered, secret));
    fs::remove_all(dir);

    // この PC で、調べ直しても、増えたり変わったりしない。かかる時間
    PcInfoHistory here;
    here.read_all({});
    const PcInfo before = here.info();
    here.read_all(L"C:\\Path of Exile 2\\PathOfExileSteam.exe"); // ゲームが見つかった時
    const PcInfo& after = here.info();
    STUTTO_ASSERT(after.gpus.size() == before.gpus.size() && after.disks.size() == before.disks.size() && after.cores == before.cores &&
                  after.monitors.size() == before.monitors.size() && after.memory_modules == before.memory_modules && after.games.size() == 1 && before.games.size() == 2);
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) here.read_changing(false);
    const double each = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / 20.0;
    here.read_last(false);
    STUTTO_ASSERT_MSG(here.changes().empty(), joined(changes_after(here, 0)));
    std::cout << "  one check while recording takes " << each << " ms\n";
    STUTTO_ASSERT(each < 50.0);
}

// ---------------------------------------------------------------------------------------------
// 終了したゲームが、Windows の一覧に残っている時
// ---------------------------------------------------------------------------------------------

// 一覧に載っているか。載っている時は、スレッドの数を返す(載っていない時は -1)
int listed_threads(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    int threads = -1;
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == pid) threads = static_cast<int>(entry.cntThreads);
    }
    CloseHandle(snapshot);
    return threads;
}

// 同じ名前のプログラムを2つ用意する。1つは動いている物、もう1つは、スレッドが無く、一覧にだけ残っている物。
// (Windows の「プロセスの写し」の機能を使うと、終了したゲームが残っている時と同じ、スレッド 0 の物が一覧に載る)
void test_ended_process() {
    std::cout << "[TEST] a game that has ended is not treated as running\n";
    std::vector<wchar_t> self(32768);
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    const std::filesystem::path exe(std::wstring(self.data(), self.size()));
    const std::string name = "stutto_ended_" + std::to_string(GetCurrentProcessId()) + ".exe";
    const auto copy = exe.parent_path() / name;
    std::filesystem::copy_file(exe, copy, std::filesystem::copy_options::overwrite_existing);

    const std::wstring event_name = L"stutto_ended_event_" + std::to_wstring(GetCurrentProcessId());
    HANDLE leave = CreateEventW(nullptr, TRUE, FALSE, event_name.c_str());
    STUTTO_ASSERT(leave != nullptr);
    std::wstring command = L"\"" + copy.wstring() + L"\" --wait " + event_name;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    STUTTO_ASSERT(CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    CloseHandle(pi.hThread);

    HPSS leftover = nullptr;
    const DWORD captured = PssCaptureSnapshot(pi.hProcess, PSS_CAPTURE_VA_CLONE, 0, &leftover);
    PSS_VA_CLONE_INFORMATION clone{};
    if (captured == ERROR_SUCCESS) PssQuerySnapshot(leftover, PSS_QUERY_VA_CLONE_INFORMATION, &clone, sizeof(clone));
    const DWORD leftover_pid = clone.VaCloneHandle ? GetProcessId(clone.VaCloneHandle) : 0;
    const int threads_before = listed_threads(leftover_pid);

    stuttometer::ProcessWatcher watcher;
    const bool prepared = watcher.set_target_for_test(name);
    const uint32_t running = watcher.find_target_pid_snapshot();
    const uint32_t running_by_name = stuttometer::resolve_process_name_to_pid(name);

    SetEvent(leave);
    WaitForSingleObject(pi.hProcess, 10000);
    for (int i = 0; i < 40 && listed_threads(pi.dwProcessId) >= 0; ++i) Sleep(50);
    const int threads_after = listed_threads(leftover_pid);
    const uint32_t ended = watcher.find_target_pid_snapshot();
    const uint32_t ended_by_name = stuttometer::resolve_process_name_to_pid(name);

    if (leftover) PssFreeSnapshot(GetCurrentProcess(), leftover);
    CloseHandle(pi.hProcess);
    CloseHandle(leave);
    std::error_code ec;
    for (int i = 0; i < 40 && !std::filesystem::remove(copy, ec); ++i) Sleep(50);

    std::cout << "  running " << pi.dwProcessId << ", left in the list " << leftover_pid << " (threads " << threads_before << " / " << threads_after
              << ")\n  found while running: " << running << " " << running_by_name << ", after it ended: " << ended << " " << ended_by_name << "\n";
    STUTTO_ASSERT(prepared);
    STUTTO_ASSERT(threads_before == 0 && threads_after == 0); // 一覧に残っている状態で調べた事を確かめる
    STUTTO_ASSERT(running == pi.dwProcessId && running_by_name == pi.dwProcessId);
    STUTTO_ASSERT(ended == 0 && ended_by_name == 0);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2 && std::string_view(argv[1]) == "--wait") {
        HANDLE leave = OpenEventA(SYNCHRONIZE, FALSE, argv[2]);
        if (leave) WaitForSingleObject(leave, 10000);
        return 0;
    }
    SetConsoleOutputCP(CP_UTF8);
    try {
        STUTTO_ASSERT(i18n::set_language("en"));
        (void)stuttometer::test::scenario_reports(); // 英語のまま動かす(文の中身を調べる場面があるため)
        test_local_time();
        test_numbers_and_vendors();
        test_guide();
        test_wrapping();
        test_audio_kinds();
        test_report_text();
        test_log_text();
        test_file_size_limit();
        test_no_personal_info();
        test_kept_files();
        test_save_dir();
        test_pc_info();
        test_pc_info_changes();
        test_ended_process();
        std::cout << ">>> All tests of the Japanese edition PASSED! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[TEST FAILED] " << e.what() << "\n";
        return 1;
    }
}
