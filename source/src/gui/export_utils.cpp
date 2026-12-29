#include "export_utils.hpp"
#include "gui_state.hpp"
#include "gui_helpers.hpp"
#include "card_renderer.hpp"
#include <stuttometer/json_reporter.hpp>
#include <stuttometer/session_bundle.hpp>
#include <stuttometer/gui_config.hpp>
#include "gui_controller.hpp"
#include "stuttometer/ai_text.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/ui_text.hpp"
#include "stuttometer/internal/gui_constants.hpp"

#include <windows.h>
#include <commctrl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>

namespace stuttometer::gui {

namespace {

bool collect_session_export_data(
    std::vector<DiagnosticReport>& reports,
    std::vector<std::vector<EtwEventRecord>>& raw_windows,
    BenchmarkSummary& summary
) {
    if (g_stutters.empty()) {
        return false;
    }

    reports.clear();
    raw_windows.clear();
    reports.reserve(g_stutters.size());
    raw_windows.reserve(g_stutters.size());
    for (const auto& item : g_stutters) {
        if (item.report) {
            reports.push_back(*item.report);
            raw_windows.push_back(item.raw_window);
        }
    }
    if (reports.empty()) {
        return false;
    }

    summary = BenchmarkSummary{};
    if (g_controller) {
        auto bench = g_controller->get_session_benchmark();
        if (bench) {
            summary = bench->get_summary();
        }
    }
    return true;
}


void show_result(HWND hwnd, HWND button, bool ok, const char* success_key) {
    show_button_feedback(hwnd, button, tr(ok ? success_key : "main.failed"), gui_constants::BUTTON_FEEDBACK_MS);
}

std::wstring make_session_default_filename() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm local_tm{};
    localtime_s(&local_tm, &t); // 名前の日時は、この PC の時刻にする
    std::wostringstream oss;
    oss << L"stutto_session_" << std::put_time(&local_tm, L"%Y%m%d_%H%M%S") << L".json";
    return oss.str();
}

// コピーする文。コピーできない時は空にして、その理由を why に入れる
std::wstring make_text_for_ai(std::wstring& why) {
    AiReadResult read;
    if (std::optional<AiRecording> recording = g_controller->latest_recording().get(g_controller->get_session_benchmark().get())) {
        read.recording = std::move(*recording);
        read.status = AiReadResult::Status::Ok;
    } else {
        read = read_latest_recording(g_controller->save_dir_in_use(g_settings_config.output_dir));
    }
    if (read.status == AiReadResult::Status::NoFile) {
        why = tr("copy_ai.no_recording");
        return {};
    }
    if (read.status == AiReadResult::Status::CannotRead) {
        why = trf("copy_ai.cannot_read", { { "file", read.file.filename().native() } });
        return {};
    }
    std::wstring text = make_ai_text(read.recording, g_controller->pc_info_text(read_gui_config()));
    if (text.empty()) {
        std::wstring started = ui::local_time(read.recording.started_utc, ui::TimeStyle::DateTime);
        started.resize((std::min)(started.size(), std::size("2026-12-29 20:00:00") - 1)); // 秒まで
        why = trf("copy_ai.nothing", { { "time", started } });
    }
    return text;
}

} // namespace

void copy_for_ai(HWND hwnd) {
    if (!g_controller) return;
    const HCURSOR cursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT)); // 長い記録では、読み終わるまで少し待つ
    std::wstring why;
    const std::wstring text = make_text_for_ai(why);
    SetCursor(cursor);
    if (text.empty()) {
        show_centered_message_box(hwnd, why.c_str(), tr("main.copy_ai"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    show_result(hwnd, g_h_btn_copy_ai, copy_utf8_to_clipboard(hwnd, utf16_to_utf8(text)), "main.copied");
}

void copy_selected_report_json(HWND hwnd) {
    std::vector<const DiagnosticReport*> selected_reports;
    if (g_h_list_stutters) {
        int lv_idx = -1;
        while ((lv_idx = ListView_GetNextItem(g_h_list_stutters, lv_idx, LVNI_SELECTED)) != -1) {
            LVITEMW lvi{};
            lvi.mask = LVIF_PARAM;
            lvi.iItem = lv_idx;
            if (ListView_GetItem(g_h_list_stutters, &lvi)) {
                const uint32_t id = static_cast<uint32_t>(lvi.lParam);
                for (const auto& rec : g_stutters) {
                    if (rec.id == id && rec.report) {
                        selected_reports.push_back(rec.report.get());
                        break;
                    }
                }
            }
        }
    }

    if (selected_reports.empty()) {
        if (g_selected_stutter_index < 0 || g_selected_stutter_index >= static_cast<int>(g_stutters.size())) {
            return;
        }
        const auto& item = g_stutters[g_selected_stutter_index];
        if (!item.report) {
            return;
        }
        selected_reports.push_back(item.report.get());
    }

    JsonReporter reporter;
    std::string json;
    if (selected_reports.size() == 1) {
        json = reporter.to_json_string(*selected_reports[0]);
    } else {
        nlohmann::json arr = nlohmann::json::array();
        for (const DiagnosticReport* report : selected_reports) {
            arr.push_back(reporter.to_json(*report));
        }
        json = arr.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    copy_utf8_to_clipboard(hwnd, json);
}

void copy_session_bundle(HWND hwnd) {
    std::vector<DiagnosticReport> reports;
    std::vector<std::vector<EtwEventRecord>> raw_windows;
    BenchmarkSummary summary{};
    if (!collect_session_export_data(reports, raw_windows, summary)) {
        return;
    }

    const nlohmann::json config_snapshot = export_config_snapshot(g_settings_config);
    std::string json;
    bool ok = SessionBundleExporter::export_session_string(
        json, reports, summary, false, nullptr, &config_snapshot, &raw_windows
    );
    if (ok) {
        ok = copy_utf8_to_clipboard(hwnd, json);
    }

    show_result(hwnd, g_h_btn_copy, ok, "main.copied");
}

void export_session_bundle(HWND hwnd) {
    std::vector<DiagnosticReport> reports;
    std::vector<std::vector<EtwEventRecord>> raw_windows;
    BenchmarkSummary summary{};
    if (!collect_session_export_data(reports, raw_windows, summary)) {
        return;
    }

    const std::wstring default_name = make_session_default_filename();
    wchar_t filename_buf[MAX_PATH]{};
    wcsncpy_s(filename_buf, default_name.c_str(), _TRUNCATE);
    if (prompt_save_file(hwnd, save_filter("file.json", L"*.json").c_str(), L"json", filename_buf)) {
        if (!IsWindow(hwnd)) {
            return;
        }
        const std::filesystem::path out_path(filename_buf);
        const nlohmann::json config_snapshot = export_config_snapshot(g_settings_config);
        const bool ok = SessionBundleExporter::export_session(
            out_path,
            reports,
            summary,
            false,
            nullptr,
            &config_snapshot,
            &raw_windows
        );
        show_result(hwnd, g_h_btn_export, ok, "main.saved");
    }
}

void copy_selected_report_card(HWND hwnd) {
    if (g_selected_stutter_index < 0 || g_selected_stutter_index >= static_cast<int>(g_stutters.size())) {
        return;
    }

    const auto& item = g_stutters[g_selected_stutter_index];
    if (!item.report) {
        return;
    }
    bool ok = CardRenderer::copy_card_to_clipboard(hwnd, *item.report, {});

    show_result(hwnd, g_h_btn_copy_card, ok, "main.copied");
}

void export_selected_report_card(HWND hwnd) {
    if (g_selected_stutter_index < 0 || g_selected_stutter_index >= static_cast<int>(g_stutters.size())) {
        return;
    }

    const auto& item = g_stutters[g_selected_stutter_index];
    if (!item.report) {
        return;
    }
    const DiagnosticReport report_copy = *item.report;
    wchar_t filename_buf[MAX_PATH] = L"stutto_card.png";
    if (prompt_save_file(hwnd, save_filter("file.png", L"*.png").c_str(), L"png", filename_buf)) {
        if (!IsWindow(hwnd)) {
            return;
        }
        bool ok = CardRenderer::save_card_to_png(report_copy, std::filesystem::path(filename_buf), {});
        show_result(hwnd, g_h_btn_export_card, ok, "main.saved");
    }
}

} // namespace stuttometer::gui
