// 言語ファイル(lang/*.json)と、文を置き換える部分の検査。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 原因の説明の文は、test_correlator.cpp の全部の場面を動かして集め、
// 1つ残らず日本語に置き換えられる事を確かめる。
// 引数に --list を付けると、集めた文と、置き換えた後の文を並べて表示する。

#include "scenario_reports.hpp"
#include "test_common.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/internal/audio_layout.hpp"
#include "stuttometer/privilege_utils.hpp"

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <windows.h>

namespace i18n = stuttometer::i18n;

static std::string narrow(const std::wstring& w) { return stuttometer::utf16_to_utf8(w); }

static bool has_non_ascii(const std::wstring& w) {
    for (wchar_t c : w) if (c > 0x7F) return true;
    return false;
}

static void write_file(const std::filesystem::path& p, const std::string& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << bytes;
}

// 配布する形: exe の隣の lang フォルダから読み込む。使えない文が1つでもあれば、知らせが出る。
static void test_shipped_files() {
    std::cout << "[TEST] language files: the lang folder next to the exe is read without any notice\n";
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    const auto dir = std::filesystem::path(exe).parent_path() / L"lang";
    for (const char* id : { "ja", "en" }) {
        STUTTO_ASSERT_MSG(std::filesystem::is_regular_file(dir / (std::string(id) + ".json")), id);
        STUTTO_ASSERT(i18n::set_language(id));
        STUTTO_ASSERT(i18n::current_language().id == id);
        for (const auto& message : i18n::take_messages()) STUTTO_ASSERT_MSG(false, narrow(message));
    }
    STUTTO_ASSERT(i18n::available_languages().size() == 2);
}

static void test_basic_lookup() {
    std::cout << "[TEST] language files: lookup and fallback\n";
    STUTTO_ASSERT(i18n::current_language().id == "en"); // 言語を選択するまでは、元の英語
    STUTTO_ASSERT(std::wstring(i18n::text("no.such.key")) == L"[?]");
    const auto keys = i18n::all_keys();
    STUTTO_ASSERT(keys.size() > 100);
    STUTTO_ASSERT(std::set<std::string>(keys.begin(), keys.end()).size() == keys.size());

    const wchar_t* kept = i18n::text("cause.disk_io_stall");
    STUTTO_ASSERT(std::wstring(kept) == L"Disk I/O Latency Stall");
    const uint32_t before = i18n::generation();
    STUTTO_ASSERT(i18n::set_language("ja"));
    STUTTO_ASSERT(i18n::generation() == before + 1);
    STUTTO_ASSERT(i18n::current_language().id == "ja");
    STUTTO_ASSERT(i18n::current_language().name == L"日本語");
    STUTTO_ASSERT(std::wstring(i18n::text("cause.disk_io_stall")) == L"ディスクの読み書き待ち");
    STUTTO_ASSERT(std::wstring(kept) == L"Disk I/O Latency Stall"); // 前の言語の文も消えない
    STUTTO_ASSERT(!i18n::set_language("zz"));
    STUTTO_ASSERT(!i18n::set_language("../en"));
    STUTTO_ASSERT(!i18n::set_language(""));
    STUTTO_ASSERT(i18n::current_language().id == "ja"); // 使えない記号の時は、変わらない
    STUTTO_ASSERT(i18n::generation() == before + 1);
}

static void test_format() {
    std::cout << "[TEST] language files: placeholders and numbers\n";
    STUTTO_ASSERT(i18n::number(12.345, 1) == L"12.3");
    STUTTO_ASSERT(i18n::number(0.0, 0) == L"0");
    STUTTO_ASSERT(i18n::number(std::numeric_limits<double>::quiet_NaN(), 1) == L"-");
    STUTTO_ASSERT(i18n::number(std::numeric_limits<double>::infinity(), 1) == L"-");
    STUTTO_ASSERT(i18n::format("detail_text.vram_demoted", { { "mb", 12.34, 1 } }) == L"メインメモリに移動: 12.3 MB");
    // 値の中の印は、もう一度置き換えない
    STUTTO_ASSERT(i18n::format("detail_text.bytes", { { "bytes", "{bytes}" } }) == L"{bytes}バイト");
    // 値が無い印は、そのまま残す(落ちない)
    STUTTO_ASSERT(i18n::format("detail_text.bytes", {}) == L"{bytes}バイト");
}

static void test_files() {
    std::cout << "[TEST] language files: missing, broken and overriding files\n";
    const auto dir = std::filesystem::temp_directory_path() / ("stutto_i18n_" + std::to_string(GetCurrentProcessId()));
    std::filesystem::remove_all(dir);

    // フォルダが無い時も、exe の中の文で動く
    i18n::set_language_directory(dir / "nothing");
    STUTTO_ASSERT(i18n::set_language("ja"));
    STUTTO_ASSERT(i18n::take_messages().empty());
    STUTTO_ASSERT(i18n::available_languages().size() == 2);
    STUTTO_ASSERT(i18n::available_languages()[0].id == "ja");

    std::filesystem::create_directories(dir);
    i18n::set_language_directory(dir);

    // 新しい言語(一部だけ訳した物)。訳が無い文・印が違う文は英語になる
    write_file(dir / "xx.json", "\xEF\xBB\xBF{\"_language\":{\"name\":\"Test\",\"font\":\"Arial\"},"
        "\"cause.disk_io_stall\":\"DISK-XX\",\"detail_text.bytes\":\"no mark\",\"unknown.key\":\"?\",\"cause.none\":5}");
    auto langs = i18n::available_languages();
    STUTTO_ASSERT(langs.size() == 3 && langs[2].id == "xx" && langs[2].name == L"Test");
    STUTTO_ASSERT(i18n::set_language("xx"));
    STUTTO_ASSERT(i18n::current_language().font == L"Arial");
    STUTTO_ASSERT(std::wstring(i18n::text("cause.disk_io_stall")) == L"DISK-XX");
    STUTTO_ASSERT(std::wstring(i18n::text("cause.none")) == L"None");
    STUTTO_ASSERT(std::wstring(i18n::text("detail_text.bytes")) == L"{bytes} bytes");
    STUTTO_ASSERT(std::wstring(i18n::text("cause.other")) == L"Other");
    STUTTO_ASSERT(i18n::take_messages().size() == 2); // 印が違う文が1つ・知らない名前が1つ
    STUTTO_ASSERT(i18n::take_messages().empty());

    // 日本語のファイルを直した時は、直した文を使い、残りは exe の中の日本語を使う
    write_file(dir / "ja.json", "{\"cause.disk_io_stall\":\"直した文\"}");
    STUTTO_ASSERT(i18n::set_language("ja"));
    STUTTO_ASSERT(std::wstring(i18n::text("cause.disk_io_stall")) == L"直した文");
    STUTTO_ASSERT(std::wstring(i18n::text("cause.other")) == L"その他");

    // 壊れたファイル・空のファイル・形が違うファイル。間違いのある場所を、選択した言語で知らせる
    const std::pair<std::string, std::wstring> broken[] = {
        { "{\"a\": ", L"1行目の7文字目付近の構文に誤りがあります" },
        { "", L"1行目の1文字目付近の構文に誤りがあります" },
        { "[1,2]", L"ファイル全体が半角の波括弧で囲まれていません" },
        { std::string("\xFF\xFE\x00", 3), L"1行目に UTF-8 ではない文字があります" },
        { "{\n\"cause.none\":\"\xFF\"}", L"2行目に UTF-8 ではない文字があります" },
        { "{\r\n  \"main.start\": \"はじめる\"\r\n  \"main.stop\": \"とめる\"\r\n}", L"3行目の" }, // 2行目の終わりの「,」が無い
    };
    for (const auto& [bytes, reason] : broken) {
        write_file(dir / "ja.json", bytes);
        STUTTO_ASSERT(i18n::set_language("ja"));
        STUTTO_ASSERT(std::wstring(i18n::text("cause.disk_io_stall")) == L"ディスクの読み書き待ち");
        auto messages = i18n::take_messages();
        STUTTO_ASSERT(messages.size() == 1);
        STUTTO_ASSERT_MSG(messages[0].starts_with(L"[言語] ja.json を読み込めませんでした(") && messages[0].find(reason) != std::wstring::npos &&
                              messages[0].find(L"アプリに組み込まれている文が使用されます") != std::wstring::npos,
                          stuttometer::utf16_to_utf8(messages[0]));
        // 選択していない言語のファイルも、理由を1回だけ知らせる
        std::filesystem::remove(dir / "ja.json");
        write_file(dir / "yy.json", bytes);
        STUTTO_ASSERT(!i18n::set_language("yy"));
        STUTTO_ASSERT(i18n::current_language().id == "ja");
        STUTTO_ASSERT(i18n::set_language("ja"));
        messages = i18n::take_messages();
        STUTTO_ASSERT(messages.size() == 1);
        STUTTO_ASSERT_MSG(messages[0].starts_with(L"[言語] yy.json を読み込めませんでした(") && messages[0].find(reason) != std::wstring::npos &&
                              messages[0].find(L"設定の「言語」に表示されていません") != std::wstring::npos,
                          stuttometer::utf16_to_utf8(messages[0]));
        STUTTO_ASSERT(i18n::available_languages().size() == 3); // ja・en・xx
        std::filesystem::remove(dir / "yy.json");
    }
    // 印の名前は、半角の小文字・数字・「_」だけ。ほかの物を囲んだ { } は、ただの文字として表示する
    write_file(dir / "yy.json", "{\"cause.none\":\"{ } {名前}\",\"status.capturing\":\"{ms}\"}");
    STUTTO_ASSERT(i18n::set_language("yy"));
    STUTTO_ASSERT(std::wstring(i18n::text("cause.none")) == L"{ } {名前}");
    STUTTO_ASSERT(i18n::format("cause.none", { { "ms", L"1" } }) == L"{ } {名前}");
    STUTTO_ASSERT(i18n::take_messages().size() == 1); // 元の文に無い印を足した status.capturing だけ
    std::filesystem::remove(dir / "yy.json");
    write_file(dir / L"韓国語.json", "{}");
    STUTTO_ASSERT(i18n::set_language("ja"));
    const auto bad_name = i18n::take_messages();
    STUTTO_ASSERT(bad_name.size() == 1 && bad_name[0].find(L"韓国語.json") != std::wstring::npos && bad_name[0].find(L"ファイル名には半角の英数字") != std::wstring::npos);
    STUTTO_ASSERT(i18n::available_languages().size() == 3);
    std::filesystem::remove_all(dir);
    i18n::set_language_directory(dir / "nothing");
    STUTTO_ASSERT(i18n::set_language("ja"));
    (void)i18n::take_messages();
}

static void check(std::map<std::string, std::wstring>& seen, std::string_view group, const std::string& english, int& failed) {
    if (english.empty()) return;
    const std::string id = std::string(group) + english;
    if (seen.contains(id)) return;
    const std::wstring ja = i18n::generated(group, english);
    seen.emplace(id, ja);
    if (!i18n::generated_matches(group, english)) {
        ++failed;
        std::cerr << "  NOT TRANSLATED [" << group << "] " << english << "\n";
    }
}

static void test_generated(bool list) {
    std::cout << "[TEST] language files: every generated sentence has a translation\n";
    STUTTO_ASSERT(i18n::set_language("ja"));
    const auto& reports = stuttometer::test::scenario_reports();
    STUTTO_ASSERT(reports.size() > 50);

    std::map<std::string, std::wstring> seen;
    std::set<std::string> hypotheses;
    int failed = 0;
    for (const auto& r : reports) {
        for (const auto& d : r.diagnoses) {
            hypotheses.insert(d.hypothesis);
            const std::string cause = "cause." + d.hypothesis;
            if (std::wstring(i18n::text(cause)) == L"[?]") { ++failed; std::cerr << "  NO NAME " << cause << "\n"; }
            check(seen, "diag.", d.summary, failed);
            for (const auto& e : d.evidence) {
                check(seen, "evidence.", e.event_type, failed);
                check(seen, "detail_text.", e.extra_info, failed);
            }
        }
        // 本物のアプリの名前(explorer.exe など)は置き換えない。決まった言葉だけを調べる。
        const std::string& name = r.attribution_process;
        if (name.find(' ') != std::string::npos || name == "Unknown") check(seen, "name.", name, failed);
    }
    for (uint16_t id = 25; id <= 50; ++id) {
        check(seen, "detail_text.", "Event " + std::to_string(id) + ": " +
              std::string(stuttometer::audio_layout::glitch_detection::glitch_event_description(id)), failed);
    }
    for (const char* n : { "Unattributed", "Unattributed Anomaly", "System Audio", "Desktop (DWM)", "System-Wide", "PID:1234",
                           "Target Process", "Target Process (PID 12)",
                           "External D3D12 Process", "dwm.exe (unresolved, System)", "Unknown Page Fault", "External Allocator",
                           "System (unresolved PID)", "System (unresolved driver)", "System Disk I/O", "nvlddmkm.sys (System)",
                           "Unknown (preempting thread PID unresolved)", "CPU Thermal Throttling (Hardware)",
                           "NT Kernel (System Memory Manager)", "Hardware / BIOS SMI Execution", "System", "System Idle",
                           "unknown_module", "unknown_module (System)", "unknown_kernel_address (System)", "PID_1234" }) {
        check(seen, "name.", n, failed);
    }
    if (list) {
        for (const auto& [en, ja] : seen) std::cout << en << "\n    => " << narrow(ja) << "\n";
    }
    std::cout << "  reports " << reports.size() << ", causes " << hypotheses.size() << ", sentences " << seen.size() << ", failed " << failed << "\n";
    STUTTO_ASSERT(failed == 0);
    STUTTO_ASSERT(hypotheses.size() >= 15);

    // 知らない文は、英語のまま返す(中身を失わない)
    STUTTO_ASSERT(i18n::generated("diag.", "Something new happened.") == L"Something new happened.");
    STUTTO_ASSERT(i18n::generated("diag.", "Severe frame delay occurred. Something new happened.") == L"Severe frame delay occurred. Something new happened.");
    STUTTO_ASSERT(i18n::generated("name.", "PathOfExileSteam.exe") == L"PathOfExileSteam.exe");
    STUTTO_ASSERT(i18n::generated("diag.", "").empty());
    STUTTO_ASSERT(has_non_ascii(i18n::generated("diag.", "Severe frame delay occurred.")));

    // 英語を選択した時は、元の文と同じになる
    STUTTO_ASSERT(i18n::set_language("en"));
    for (const auto& r : reports) {
        for (const auto& d : r.diagnoses) STUTTO_ASSERT(narrow(i18n::generated("diag.", d.summary)) == d.summary);
    }
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    const bool list = (argc > 1 && std::string_view(argv[1]) == "--list");
    try {
        test_shipped_files();
        test_basic_lookup();
        test_format();
        test_files();
        STUTTO_ASSERT(i18n::set_language("en"));
        (void)stuttometer::test::scenario_reports(); // 英語のまま動かす(文の中身を調べる場面があるため)
        test_generated(list);
        std::cout << ">>> All language file tests PASSED! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[TEST FAILED] " << e.what() << "\n";
        return 1;
    }
}
