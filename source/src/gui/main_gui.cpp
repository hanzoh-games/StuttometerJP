#include "gui_controller.hpp"
#include "card_renderer.hpp"
#include "osd_toast.hpp"
#include "benchmark_view.hpp"
#include "sound_cues.hpp"
#include "theme.hpp"
#include "gui_state.hpp"
#include "gui_helpers.hpp"
#include "dark_controls.hpp"
#include "export_utils.hpp"
#include "settings_dialog.hpp"
#include "save_notice.hpp"
#include "print_screen.hpp"
#include "single_instance.hpp"
#include "scroll_view.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/ui_text.hpp"
#include "stuttometer/internal/gui_constants.hpp"
#include "stuttometer/trigger_engine.hpp"
#include "resource.h"

#include <windows.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <locale.h>
#include <filesystem>

#include <vector>
#include <deque>
#include <string>
#include <sstream>
#include <iomanip>
#include <memory>
#include <algorithm>
#include <array>
#include <iterator>
#include <cmath>

namespace stuttometer::gui {

static HWND g_h_sev_tooltip = nullptr;
static std::wstring g_sev_tooltip_text;
static bool g_browse_dialog_open = false;

static void update_severity_filter_tooltip() {
    const ReportSeverity active_min_sev = g_settings_config.min_report_severity;

    g_sev_tooltip_text = tr("tip.show");

    if (g_settings_config.list_severity_filter == ReportSeverity::ALL &&
        active_min_sev > ReportSeverity::ALL) {
        g_sev_tooltip_text += L"\n";
        g_sev_tooltip_text += tr(active_min_sev == ReportSeverity::DANGER ? "tip.show_severe" : "tip.show_noticeable");
    }
}

// Fixed-width geometry helper for the bottom status bar
static RECT get_status_bar_rect(int client_width, int client_height) {
    const int status_h = scale_dpi(26);
    return { 0, client_height - status_h, client_width, client_height };
}

static void invalidate_inflated_rect(HWND hwnd, const RECT& base_rc) noexcept {
    const int pad = scale_dpi(2);
    RECT rc_inv = { base_rc.left - pad, base_rc.top - pad, base_rc.right + pad, base_rc.bottom + pad };
    InvalidateRect(hwnd, &rc_inv, FALSE);
}

static void invalidate_status_pill(HWND hwnd) noexcept {
    const ScrollState view = scroll_view_state(hwnd);
    RECT rc = get_status_bar_rect(view.width, view.height);
    OffsetRect(&rc, -view.x, -view.y);
    invalidate_inflated_rect(hwnd, rc);
}

static void invalidate_telemetry_badge(HWND hwnd) noexcept {
    invalidate_status_pill(hwnd);
}

static void invalidate_inspector_header(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd) || !g_h_edit_inspector || !IsWindow(g_h_edit_inspector)) {
        return;
    }
    RECT client_rc{};
    GetClientRect(hwnd, &client_rc);
    RECT insp_wnd_rc{};
    GetWindowRect(g_h_edit_inspector, &insp_wnd_rc);
    POINT pt_insp = { insp_wnd_rc.left, insp_wnd_rc.top };
    ScreenToClient(hwnd, &pt_insp);
    RECT rc_hdr = { 0, pt_insp.y - scale_dpi(34), client_rc.right, pt_insp.y };
    InvalidateRect(hwnd, &rc_hdr, FALSE);
}

// 画面の左下に表示する状態
static std::wstring get_status_bar_text() {
    const GuiSessionState state = g_current_session_state;
    if (g_is_target_waiting && state != GuiSessionState::STOPPING && state != GuiSessionState::IDLE) {
        const std::wstring name = !g_armed_target_name.empty()
            ? utf8_to_wstring(g_armed_target_name)
            : (!g_browsed_target_process_name.empty() ? utf8_to_wstring(g_browsed_target_process_name) : std::wstring(tr("status.target")));
        return trf(g_degraded_banner_active ? "status.waiting_partial" : "status.waiting", { { "name", name } });
    }
    switch (state) {
        case GuiSessionState::STARTING:             return tr("status.starting");
        case GuiSessionState::RUNNING:              return tr("status.capturing");
        case GuiSessionState::DEGRADED_USER_ONLY:   return tr("status.partial_no_kernel");
        case GuiSessionState::DEGRADED_KERNEL_ONLY: return tr("status.partial_no_user");
        case GuiSessionState::STOPPING:             return tr("status.stopping");
        case GuiSessionState::IDLE:
        default:
            if (!g_stutters.empty() || g_capture_elapsed_seconds > 0) {
                return tr(g_degraded_banner_active ? "status.idle_done_partial" : "status.idle_done");
            }
            return tr(g_degraded_banner_active ? "status.idle_partial" : "status.idle");
    }
}

static std::wstring get_trigger_mode_text() {
    if (g_settings_config.frame_trigger_mode == FrameTriggerMode::STATIC_ONLY) {
        if (!g_settings_config.present_threshold_manual) {
            return tr("detect.static_auto");
        }
        int fps_val = static_cast<int>(std::round((g_settings_config.present_threshold_ms > 0.0) ? (1000.0 / g_settings_config.present_threshold_ms) : 60.0));
        return trf("detect.static_fps", { { "fps", fps_val } });
    }
    switch (g_settings_config.detection_preset) {
        case DetectionPreset::BALANCED:     return tr("detect.balanced");
        case DetectionPreset::COMPETITIVE:  return tr("detect.competitive");
        case DetectionPreset::CONSERVATIVE: return tr("detect.conservative");
        case DetectionPreset::FORENSIC:     return tr("detect.forensic");
        case DetectionPreset::CUSTOM:
        default:                            return tr("detect.custom");
    }
}

static int get_trigger_mode_text_width(HWND hwnd) {
    std::wstring text = get_trigger_mode_text();
    HDC hdc = GetDC(hwnd);
    if (!hdc) return scale_dpi(125);
    HFONT old_font = static_cast<HFONT>(SelectObject(hdc, g_font_ui_bold));
    RECT rc{};
    DrawTextW(hdc, text.c_str(), -1, &rc, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);
    ReleaseDC(hwnd, hdc);
    return (rc.right - rc.left) + scale_dpi(2);
}

static RECT get_trigger_mode_text_rect(HWND hwnd, int width) {
    const int margin = scale_dpi(16);
    const int act_y = scale_dpi(46) + scale_dpi(10);
    const int act_h = scale_dpi(28);
    const int mode_w = get_trigger_mode_text_width(hwnd);
    return { width - margin - mode_w, act_y, width - margin, act_y + act_h };
}

// OSD notification cooldown state
static uint64_t g_last_osd_toast_tick = 0;

static void reset_osd_aggregation_state() {
    g_last_osd_toast_tick = 0;
}

// Forward declarations
static void update_inspector(int selected_index);
static void update_clear_button_state();

static void update_fonts_for_dpi(UINT dpi) {
    create_theme_fonts(dpi);
    apply_fonts_to_main_controls();

    // Propagate to open Settings Dialog controls
    if (g_h_settings_dlg && IsWindow(g_h_settings_dlg)) {
        settings_dialog_apply_fonts(g_h_settings_dlg);
    }
}

static void sync_inspector_scrollbar(HWND hEdit) noexcept {
    if (!hEdit || !IsWindow(hEdit)) return;

    RECT rc_client{};
    GetClientRect(hEdit, &rc_client);
    const int client_h = rc_client.bottom - rc_client.top;

    int line_h = scale_dpi(13);
    HDC hdc = GetDC(hEdit);
    if (hdc) {
        HFONT hFont = reinterpret_cast<HFONT>(SendMessageW(hEdit, WM_GETFONT, 0, 0));
        HGDIOBJ old_font = hFont ? SelectObject(hdc, hFont) : nullptr;
        TEXTMETRICW tm{};
        if (GetTextMetricsW(hdc, &tm) && tm.tmHeight > 0) {
            line_h = tm.tmHeight + tm.tmExternalLeading;
        }
        if (old_font) SelectObject(hdc, old_font);
        ReleaseDC(hEdit, hdc);
    }

    const int line_count = static_cast<int>(SendMessageW(hEdit, EM_GETLINECOUNT, 0, 0));
    const int visible_lines = (line_h > 0 && client_h > 0) ? (client_h / line_h) : 1;
    ShowScrollBar(hEdit, SB_VERT, (line_count > visible_lines) ? TRUE : FALSE);
}

/// この PC の GPU の会社(1回だけ調べる)
static const std::vector<ui::GpuVendor>& gpu_vendors() {
    static const std::vector<ui::GpuVendor> found = ui::detect_gpu_vendors();
    return found;
}

// 一覧で選択した行を、決めた色で描く。Windows の配色に任せると、上から別の色を塗られて、ほかの行と見分けられないため。
static bool draw_selected_row(HDC hdc, int item) {
    HWND list = g_h_list_stutters;
    if (!hdc || !(ListView_GetItemState(list, item, LVIS_SELECTED) & LVIS_SELECTED)) return false;
    RECT row{};
    if (!ListView_GetItemRect(list, item, &row, LVIR_BOUNDS)) return false;
    SetDCBrushColor(hdc, COLOR_LIST_SEL);
    FillRect(hdc, &row, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    const HGDIOBJ old_font = SelectObject(hdc, g_font_ui);
    const int old_mode = SetBkMode(hdc, TRANSPARENT);
    const COLORREF old_color = SetTextColor(hdc, RGB(255, 255, 255));
    const int columns = Header_GetItemCount(ListView_GetHeader(list));
    for (int column = 0; column < columns; ++column) {
        RECT cell{};
        if (!ListView_GetSubItemRect(list, item, column, column == 0 ? LVIR_LABEL : LVIR_BOUNDS, &cell)) continue;
        // ほかの行(Windows が描く文字)と、書き始める位置をそろえる
        cell.left += (column == 0) ? 2 : 6;
        cell.right -= (column == 0) ? 2 : 6;
        std::array<wchar_t, 512> text{};
        ListView_GetItemText(list, item, column, text.data(), static_cast<int>(text.size()));
        DrawTextW(hdc, text.data(), -1, &cell, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SetTextColor(hdc, old_color);
    SetBkMode(hdc, old_mode);
    SelectObject(hdc, old_font);
    return true;
}

// 詳細の欄に表示中の文。幅や字の大きさが変わった時に、折り返しを直すために残しておく。
static std::vector<ui::DetailLine> g_inspector_lines;
static HFONT g_inspector_font = nullptr;
static int g_inspector_width = 0;

// 値を書き始める位置(タブの位置)を、点の数で決める。
// 欄が使う単位は字の形によって変わるので、実際に文字を置いて測ってから決める。
static void calibrate_inspector_tab(HWND hEdit, int tab_px) {
    apply_inspector_margins();
    DWORD units = 200;
    SendMessageW(hEdit, EM_SETTABSTOPS, 1, reinterpret_cast<LPARAM>(&units));
    SetWindowTextW(hEdit, L"\tx");
    const int left = static_cast<short>(LOWORD(SendMessageW(hEdit, EM_POSFROMCHAR, 0, 0)));
    const int right = static_cast<short>(LOWORD(SendMessageW(hEdit, EM_POSFROMCHAR, 1, 0)));
    if (right > left) {
        units = static_cast<DWORD>(std::max(1, MulDiv(static_cast<int>(units), tab_px, right - left)));
        SendMessageW(hEdit, EM_SETTABSTOPS, 1, reinterpret_cast<LPARAM>(&units));
    }
}

static void render_inspector() {
    HWND hEdit = g_h_edit_inspector;
    if (!hEdit || !IsWindow(hEdit)) return;
    RECT rc{};
    GetWindowRect(hEdit, &rc);
    const int tab_px = scale_dpi(i18n::current_language().detail_tab_px);
    // 縦の棒が付いても付かなくても同じ所で折り返すように、棒の幅はいつも引いておく
    const int width = (rc.right - rc.left) - GetSystemMetricsForDpi(SM_CXVSCROLL, g_current_dpi ? g_current_dpi : 96)
                      - scale_dpi(INSPECTOR_MARGIN_LEFT) - scale_dpi(INSPECTOR_MARGIN_RIGHT) - scale_dpi(6);
    if (width <= 0) return;

    SendMessageW(hEdit, WM_SETREDRAW, FALSE, 0);
    if (g_inspector_font != g_font_mono) calibrate_inspector_tab(hEdit, tab_px);
    g_inspector_font = g_font_mono;
    g_inspector_width = width;

    std::wstring text;
    if (HDC hdc = GetDC(hEdit)) {
        const HGDIOBJ old_font = SelectObject(hdc, g_font_mono);
        text = ui::compose_detail(g_inspector_lines, width, tab_px, [hdc](std::wstring_view s) {
            SIZE size{};
            GetTextExtentPoint32W(hdc, s.data(), static_cast<int>(s.size()), &size);
            return static_cast<int>(size.cx);
        });
        SelectObject(hdc, old_font);
        ReleaseDC(hEdit, hdc);
    }
    SetWindowTextW(hEdit, text.c_str());
    SendMessageW(hEdit, WM_SETREDRAW, TRUE, 0);
    sync_inspector_scrollbar(hEdit);
    InvalidateRect(hEdit, nullptr, TRUE);
}

// 幅か字の大きさが変わっていれば、折り返しを直す
static void rewrap_inspector_if_needed() {
    HWND hEdit = g_h_edit_inspector;
    if (!hEdit || !IsWindow(hEdit) || g_inspector_lines.empty()) return;
    RECT rc{};
    GetWindowRect(hEdit, &rc);
    const int width = (rc.right - rc.left) - GetSystemMetricsForDpi(SM_CXVSCROLL, g_current_dpi ? g_current_dpi : 96)
                      - scale_dpi(INSPECTOR_MARGIN_LEFT) - scale_dpi(INSPECTOR_MARGIN_RIGHT) - scale_dpi(6);
    if (width == g_inspector_width && g_inspector_font == g_font_mono) return;
    render_inspector();
}

// Update UI Inspector with details of selected stutter report
static void update_inspector(int selected_index) {
    const bool selected = selected_index >= 0 &&
        selected_index < static_cast<int>(g_stutters.size()) &&
        g_stutters[selected_index].report;

    if (selected) {
        const auto& item = g_stutters[selected_index];
        g_inspector_lines = ui::report_lines(item.id, *item.report);
        render_inspector();
    } else {
        // 選択していない時は、使い方と、アプリからのメッセージを表示する
        const int prev_first_line = static_cast<int>(SendMessageW(g_h_edit_inspector, EM_GETFIRSTVISIBLELINE, 0, 0));
        ui::GuideInput guide;
        guide.save_dir = g_controller ? g_controller->save_dir_in_use(g_settings_config.output_dir) : g_settings_config.output_dir;
        guide.gpu_vendors = gpu_vendors();
        {
            std::lock_guard<std::mutex> lock(g_engine_logs_mutex);
            guide.logs.assign(g_engine_logs.begin(), g_engine_logs.end());
        }
        g_inspector_lines = ui::guide_lines(guide);
        render_inspector();
        if (prev_first_line > 0) {
            SendMessageW(g_h_edit_inspector, EM_LINESCROLL, 0, prev_first_line);
        }
    }

    const BOOL can_card = (selected && CardRenderer::is_initialized()) ? TRUE : FALSE;
    EnableWindow(g_h_btn_export_card, can_card);
    EnableWindow(g_h_btn_copy_card, can_card);
}

static void insert_record_into_listview(const StutterRecord& rec, int item_index) {
    LVITEMW lvi{};
    lvi.mask = LVIF_TEXT | LVIF_PARAM;
    lvi.iItem = item_index;
    lvi.iSubItem = 0;
    std::wstring id_str = std::to_wstring(rec.id);
    lvi.pszText = id_str.data();
    lvi.lParam = static_cast<LPARAM>(rec.id);

    ListView_InsertItem(g_h_list_stutters, &lvi);

    // 時刻は、この PC の時刻で表示する(保存するファイルの中は、世界標準時のまま)
    std::wstring w_time = ui::local_time(rec.timestamp, ui::TimeStyle::TimeOnly);
    std::wstring w_proc = ui::part_name(rec.process_name);
    std::wstring w_trig = rec.report ? ui::detected_by(*rec.report) : std::wstring{};

    std::wstring w_dur;
    if (rec.report && rec.report->trigger.source == TriggerSource::AUDIO_GLITCH) {
        w_dur = trf("list.audio_count", { { "count", std::max<uint32_t>(1, rec.report->trigger.glitch_count) } });
    } else {
        w_dur = i18n::number(rec.duration_ms, 1) + L" ms";
    }

    std::wstring w_diag = ui::cause_name(rec.top_hypothesis);
    std::wstring w_conf = std::to_wstring(static_cast<int>(rec.confidence * 100.0 + 0.5)) + L"%";

    ListView_SetItemText(g_h_list_stutters, item_index, 1, w_time.data());
    ListView_SetItemText(g_h_list_stutters, item_index, 2, w_proc.data());
    ListView_SetItemText(g_h_list_stutters, item_index, 3, w_trig.data());
    ListView_SetItemText(g_h_list_stutters, item_index, 4, w_dur.data());
    ListView_SetItemText(g_h_list_stutters, item_index, 5, w_diag.data());
    ListView_SetItemText(g_h_list_stutters, item_index, 6, w_conf.data());
}

static int get_stutter_index_from_listview(int lv_item_idx) {
    if (lv_item_idx < 0) return -1;
    LVITEMW lvi{};
    lvi.mask = LVIF_PARAM;
    lvi.iItem = lv_item_idx;
    if (ListView_GetItem(g_h_list_stutters, &lvi)) {
        uint32_t id = static_cast<uint32_t>(lvi.lParam);
        for (size_t i = 0; i < g_stutters.size(); ++i) {
            if (g_stutters[i].id == id) {
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

static void refresh_stutter_listview() {
    SendMessageW(g_h_list_stutters, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_h_list_stutters);

    int insert_idx = 0;
    int reselect_lv_idx = -1;
    for (size_t i = 0; i < g_stutters.size(); ++i) {
        const auto& rec = g_stutters[i];
        if (stuttometer::meets_min_severity(rec.severity, g_settings_config.list_severity_filter)) {
            insert_record_into_listview(rec, insert_idx);
            if (g_selected_stutter_index >= 0 && static_cast<size_t>(g_selected_stutter_index) == i) {
                reselect_lv_idx = insert_idx;
            }
            insert_idx++;
        }
    }

    if (reselect_lv_idx >= 0) {
        ListView_SetItemState(g_h_list_stutters, reselect_lv_idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_h_list_stutters, reselect_lv_idx, FALSE);
    } else {
        g_selected_stutter_index = -1;
        update_inspector(-1);
        invalidate_inspector_header(g_hwnd_main);
    }

    SendMessageW(g_h_list_stutters, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_h_list_stutters, NULL, TRUE);
}

// Insert new report item into UI
static void handle_new_report(
    std::unique_ptr<DiagnosticReport> report,
    std::vector<EtwEventRecord> raw_window = {}
) {
    if (!report) return;

    StutterRecord rec{};
    rec.id = g_next_stutter_id++;
    rec.timestamp = report->timestamp_utc;
    if (!report->target_process.empty()) {
        rec.process_name = report->target_process;
    } else if (report->trigger.target_pid != 0) {
        rec.process_name = "PID:" + std::to_string(report->trigger.target_pid);
    } else if (report->trigger.source == TriggerSource::AUDIO_GLITCH) {
        rec.process_name = "System Audio";
    } else if (report->trigger.source == TriggerSource::DWM_GLITCH) {
        rec.process_name = "Desktop (DWM)";
    } else {
        rec.process_name = "System-Wide";
    }
    rec.duration_ms = report->trigger.duration_ms;

    if (!report->diagnoses.empty()) {
        rec.top_hypothesis = report->diagnoses[0].hypothesis;
        rec.confidence = report->diagnoses[0].confidence;
    } else {
        rec.top_hypothesis = "none";
        rec.confidence = 0.0;
    }

    if (report->trigger.source == TriggerSource::AUDIO_GLITCH) {
        g_session_audio_count++;
    } else if (report->network) {
        g_session_network_count++;
    } else {
        g_session_stutter_count++;
    }

    const double vblank_ref = (report->hardware_vblank_ms > 0.0)
        ? report->hardware_vblank_ms
        : report->present_threshold_ms;
    rec.severity = stuttometer::classify_severity(report->trigger, vblank_ref);
    rec.report = std::move(report);
    rec.raw_window = std::move(raw_window);
    g_stutters.push_back(std::move(rec));

    // Retain raw event windows for up to 8 newest reports and at most 16 MiB total
    // so full-tier event storms cannot bloat GUI working set; cleared windows export
    // as raw_coverage: "none".
    constexpr size_t MAX_RETAINED_RAW_WINDOWS = 8;
    constexpr size_t MAX_RETAINED_RAW_BYTES = 16ULL * 1024ULL * 1024ULL;
    size_t retained_windows = 0;
    size_t retained_bytes = 0;
    for (auto it = g_stutters.rbegin(); it != g_stutters.rend(); ++it) {
        if (it->raw_window.empty()) {
            continue;
        }
        const size_t win_bytes = it->raw_window.size() * sizeof(EtwEventRecord);
        if (retained_windows < MAX_RETAINED_RAW_WINDOWS &&
            retained_bytes + win_bytes <= MAX_RETAINED_RAW_BYTES) {
            ++retained_windows;
            retained_bytes += win_bytes;
        } else {
            std::vector<EtwEventRecord>().swap(it->raw_window);
        }
    }

    constexpr size_t MAX_STUTTER_HISTORY = 500;
    if (g_stutters.size() > MAX_STUTTER_HISTORY) {
        uint32_t popped_id = g_stutters.front().id;
        g_stutters.pop_front();

        LVITEMW lvi{};
        lvi.mask = LVIF_PARAM;
        lvi.iItem = 0;
        if (ListView_GetItem(g_h_list_stutters, &lvi) && static_cast<uint32_t>(lvi.lParam) == popped_id) {
            ListView_DeleteItem(g_h_list_stutters, 0);
        }

        if (g_selected_stutter_index > 0) {
            --g_selected_stutter_index;
        } else if (g_selected_stutter_index == 0) {
            g_selected_stutter_index = -1;
            update_inspector(-1);
            invalidate_inspector_header(g_hwnd_main);
        }
    }

    const auto& last_rec = g_stutters.back();
    const bool passes_filter = stuttometer::meets_min_severity(last_rec.severity, g_settings_config.list_severity_filter);

    g_has_received_data = true;

    if (passes_filter) {
        int new_lv_index = ListView_GetItemCount(g_h_list_stutters);
        insert_record_into_listview(last_rec, new_lv_index);

        const bool has_multi_sel = (ListView_GetSelectedCount(g_h_list_stutters) > 1);
        const bool should_follow = !has_multi_sel &&
                                   (g_selected_stutter_index < 0 || g_selected_stutter_index == static_cast<int>(g_stutters.size() - 2));
        if (should_follow) {
            ListView_SetItemState(g_h_list_stutters, -1, 0, LVIS_SELECTED);
            ListView_SetItemState(g_h_list_stutters, new_lv_index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(g_h_list_stutters, new_lv_index, FALSE);
            g_selected_stutter_index = static_cast<int>(g_stutters.size() - 1);
            update_inspector(g_selected_stutter_index);
            invalidate_inspector_header(g_hwnd_main);
        }
    }

    update_clear_button_state();
    update_metrics_text();

    invalidate_status_pill(g_hwnd_main);
    invalidate_telemetry_badge(g_hwnd_main);
}

static void update_clear_button_state() {
    bool is_idle = (g_current_session_state == GuiSessionState::IDLE);
    bool has_logs = false;
    {
        std::lock_guard<std::mutex> lock(g_engine_logs_mutex);
        has_logs = !g_engine_logs.empty();
    }
    bool has_data = g_has_received_data || !g_stutters.empty() || has_logs || g_degraded_banner_active;
    EnableWindow(g_h_btn_clear, (is_idle && has_data) ? TRUE : FALSE);
    BOOL has_stutters = !g_stutters.empty() ? TRUE : FALSE;
    if (g_h_btn_export) EnableWindow(g_h_btn_export, has_stutters);
    if (g_h_btn_copy) EnableWindow(g_h_btn_copy, has_stutters);
}

// Clear history with explicit ListView invalidation
static void clear_stutter_history() {
    ListView_DeleteAllItems(g_h_list_stutters);
    g_stutters.clear();
    {
        std::lock_guard<std::mutex> lock(g_engine_logs_mutex);
        g_engine_logs.clear();
    }
    g_has_received_data = false;
    g_selected_stutter_index = -1;
    g_next_stutter_id = 1;
    g_session_stutter_count = 0;
    g_session_audio_count = 0;
    g_session_network_count = 0;
    g_capture_start_tick = 0;
    g_capture_elapsed_seconds = 0;
    const bool had_degraded_banner = g_degraded_banner_active;
    g_degraded_banner_active = false;
    g_degraded_banner_text.clear();
    reset_osd_aggregation_state();
    g_osd_toast.hide();
    if (had_degraded_banner && g_hwnd_main) {
        relayout_main_window();
    }
    if (g_controller) {
        g_controller->clear_degraded_state();
        auto bench = g_controller->get_session_benchmark();
        if (bench) {
            if (g_controller->is_capturing()) {
                bench->reset();
                g_controller->notify_gui_activated();
            } else {
                bench->retarget(0);
                g_controller->latest_recording().forget(); // この後の「AI 用にコピー」は、保存してある記録を使う
            }
        }
    }
    update_metrics_text();
    update_inspector(-1);
    update_clear_button_state();
    InvalidateRect(g_h_list_stutters, NULL, TRUE);
    InvalidateRect(g_hwnd_main, NULL, FALSE);
}

// 「対象」の欄の1行(アプリの名前と、その窓の題)
static std::wstring process_item_text(const ProcessEntry& p) {
    constexpr size_t MAX_TITLE_CHARS = 60;
    if (p.window_title.empty()) return p.name;
    return trf("main.target_item", { { "name", p.name }, { "title", p.window_title.substr(0, MAX_TITLE_CHARS) } });
}

// 言語を変更した時に、「対象」の欄の文を作り直す(選択はそのまま)
static void relabel_process_combo() {
    if (!g_h_combo_process || !IsWindow(g_h_combo_process)) return;
    const LRESULT sel = SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0);
    const int count = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0));
    for (int row = 0; row < count; ++row) {
        const LRESULT data = SendMessageW(g_h_combo_process, CB_GETITEMDATA, row, 0);
        std::wstring text;
        if (data == -1) {
            text = tr("main.target_all");
        } else if (data >= 0 && data < static_cast<LRESULT>(g_cached_processes.size())) {
            text = process_item_text(g_cached_processes[data]);
        } else {
            continue; // 「参照」で選択しただけのアプリは、名前だけなので変わらない
        }
        SendMessageW(g_h_combo_process, CB_DELETESTRING, row, 0);
        SendMessageW(g_h_combo_process, CB_INSERTSTRING, row, reinterpret_cast<LPARAM>(text.c_str()));
        SendMessageW(g_h_combo_process, CB_SETITEMDATA, row, data);
    }
    if (sel != CB_ERR) SendMessageW(g_h_combo_process, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
}

// Populate Process Combobox
static void handle_processes_updated(std::unique_ptr<ProcessList> procs) {
    if (!procs) return;

    static std::string s_last_browsed_seen;
    bool browsed_changed = (g_browsed_target_process_name != s_last_browsed_seen);
    s_last_browsed_seen = g_browsed_target_process_name;

    if (*procs == g_cached_processes && !browsed_changed) {
        // 窓を表示しているアプリが1つも無い時も、対象の欄を空のままにしない
        if (SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0) == 0) {
            const LRESULT all = SendMessageW(g_h_combo_process, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr("main.target_all")));
            SendMessageW(g_h_combo_process, CB_SETITEMDATA, static_cast<WPARAM>(all), static_cast<LPARAM>(-1));
            SendMessageW(g_h_combo_process, CB_SETCURSEL, static_cast<WPARAM>(all), 0);
        }
        return; // List is identical, zero UI churn or listbox flicker
    }

    bool same_identities = (procs->size() == g_cached_processes.size());
    if (same_identities) {
        for (size_t i = 0; i < procs->size(); ++i) {
            if ((*procs)[i].pid != g_cached_processes[i].pid || (*procs)[i].name != g_cached_processes[i].name) {
                same_identities = false;
                break;
            }
        }
    }

    if (same_identities && !browsed_changed) {
        int cur_sel = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0));
        int count = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0));
        for (size_t i = 0; i < procs->size(); ++i) {
            const auto& p = (*procs)[i];
            if (p.window_title != g_cached_processes[i].window_title) {
                g_cached_processes[i].window_title = p.window_title;
                std::wstring item_str = process_item_text(p);
                int item_idx = CB_ERR;
                for (int row = 0; row < count; ++row) {
                    if (SendMessageW(g_h_combo_process, CB_GETITEMDATA, row, 0) == static_cast<LRESULT>(i)) {
                        item_idx = row;
                        break;
                    }
                }
                if (item_idx != CB_ERR) {
                    SendMessageW(g_h_combo_process, CB_DELETESTRING, item_idx, 0);
                    SendMessageW(g_h_combo_process, CB_INSERTSTRING, item_idx, reinterpret_cast<LPARAM>(item_str.c_str()));
                    SendMessageW(g_h_combo_process, CB_SETITEMDATA, item_idx, static_cast<LPARAM>(i));
                }
            }
        }
        if (cur_sel != CB_ERR) {
            SendMessageW(g_h_combo_process, CB_SETCURSEL, static_cast<WPARAM>(cur_sel), 0);
        }
        return;
    }

    std::wstring selected_proc_name;
    int cur_sel = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0));
    if (cur_sel > 0) {
        LRESULT data = SendMessageW(g_h_combo_process, CB_GETITEMDATA, cur_sel, 0);
        if (data >= 0 && data < static_cast<LRESULT>(g_cached_processes.size())) {
            selected_proc_name = g_cached_processes[data].name;
        }
    }

    g_cached_processes = *procs;

    SendMessageW(g_h_combo_process, CB_RESETCONTENT, 0, 0);
    int all_idx = static_cast<int>(SendMessageW(g_h_combo_process, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr("main.target_all"))));
    SendMessageW(g_h_combo_process, CB_SETITEMDATA, all_idx, static_cast<LPARAM>(-1));

    // Synthetic entry insertion if browsed target is set and not currently running
    int synth_idx = CB_ERR;
    if (!g_browsed_target_process_name.empty()) {
        std::wstring browsed_w = utf8_to_wstring(g_browsed_target_process_name);
        bool match_exists = false;
        for (const auto& p : g_cached_processes) {
            if (_wcsicmp(p.name.c_str(), browsed_w.c_str()) == 0) {
                match_exists = true;
                break;
            }
        }
        if (!match_exists) {
            synth_idx = static_cast<int>(SendMessageW(g_h_combo_process, CB_ADDSTRING, 0,
                                         reinterpret_cast<LPARAM>(browsed_w.c_str())));
            SendMessageW(g_h_combo_process, CB_SETITEMDATA, synth_idx, static_cast<LPARAM>(-2));
        }
    }

    std::wstring last_target_w = utf8_to_wstring(g_settings_last_target_process);
    std::wstring browsed_w = utf8_to_wstring(g_browsed_target_process_name);
    int found_idx = CB_ERR;
    for (size_t i = 0; i < g_cached_processes.size(); ++i) {
        const auto& p = g_cached_processes[i];
        std::wstring item = process_item_text(p);
        int item_idx = static_cast<int>(SendMessageW(g_h_combo_process, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str())));
        SendMessageW(g_h_combo_process, CB_SETITEMDATA, item_idx, static_cast<LPARAM>(i));

        if (!browsed_w.empty() && _wcsicmp(p.name.c_str(), browsed_w.c_str()) == 0) {
            found_idx = item_idx;
        } else if (browsed_w.empty() && found_idx == CB_ERR && !selected_proc_name.empty() && _wcsicmp(p.name.c_str(), selected_proc_name.c_str()) == 0) {
            found_idx = item_idx;
        } else if (browsed_w.empty() && found_idx == CB_ERR && !last_target_w.empty() && _wcsicmp(p.name.c_str(), last_target_w.c_str()) == 0) {
            found_idx = item_idx;
        }
    }

    if (found_idx != CB_ERR) {
        SendMessageW(g_h_combo_process, CB_SETCURSEL, static_cast<WPARAM>(found_idx), 0);
        if (g_controller && g_controller->is_capturing() && !g_settings_last_target_process.empty()) {
            auto cfg = read_gui_config();
            g_controller->update_target_filter(cfg.target_pid, cfg.target_process_name);
        }
    } else if (synth_idx != CB_ERR) {
        SendMessageW(g_h_combo_process, CB_SETCURSEL, static_cast<WPARAM>(synth_idx), 0);
    } else {
        SendMessageW(g_h_combo_process, CB_SETCURSEL, 0, 0);
    }
    g_settings_last_target_process.clear();
    InvalidateRect(g_h_combo_process, NULL, TRUE);

    // If the dropdown list is currently dropped open, dynamically resize the listbox window
    // so no black unpainted gap or incorrect scroll height remains
    if (SendMessageW(g_h_combo_process, CB_GETDROPPEDSTATE, 0, 0)) {
        COMBOBOXINFO cbi = { sizeof(COMBOBOXINFO) };
        if (GetComboBoxInfo(g_h_combo_process, &cbi) && cbi.hwndList && IsWindow(cbi.hwndList)) {
            RECT rc_list;
            GetWindowRect(cbi.hwndList, &rc_list);
            int item_h = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETITEMHEIGHT, 0, 0));
            if (item_h <= 0) item_h = scale_dpi(22);
            int total_items = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0));
            int max_visible = 10;
            int visible_items = (total_items > max_visible) ? max_visible : total_items;
            int new_h = visible_items * item_h + scale_dpi(2);
            SetWindowPos(cbi.hwndList, NULL, 0, 0, rc_list.right - rc_list.left, new_h,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(cbi.hwndList, NULL, TRUE);
        }
    }
}

// Update session state
static std::wstring format_etw_banner_reason(uint32_t win32_err) {
    switch (win32_err) {
        case ERROR_ACCESS_DENIED:       return tr("banner.err_access");
        case ERROR_ALREADY_EXISTS:      return tr("banner.err_exists");
        case ERROR_NO_SYSTEM_RESOURCES: return tr("banner.err_slots");
        case ERROR_NOT_FOUND:           return tr("banner.err_not_found");
        default:                        return i18n::generated("word.", format_etw_start_error(win32_err));
    }
}

static void sync_degraded_banner_from_controller(GuiSessionState state) {
    if (state == GuiSessionState::STARTING) {
        g_degraded_banner_active = false;
        g_degraded_banner_text.clear();
        return;
    }

    const bool show_kernel_deg =
        (g_controller && g_controller->session_degraded_kernel()) ||
        (state == GuiSessionState::DEGRADED_USER_ONLY);
    const bool show_user_deg =
        (g_controller && g_controller->session_degraded_user()) ||
        (state == GuiSessionState::DEGRADED_KERNEL_ONLY);

    if (show_kernel_deg) {
        const uint32_t kerr = g_controller ? g_controller->last_kernel_start_error() : 0;
        const bool full = stuttometer::is_full_provider_tier(g_settings_config.provider_tier);
        g_degraded_banner_active = true;
        if (kerr != 0) {
            g_degraded_banner_text = trf(full ? "banner.kernel_failed_full" : "banner.kernel_failed",
                                         { { "reason", format_etw_banner_reason(kerr) } });
        } else {
            g_degraded_banner_text = tr(full ? "banner.kernel_stopped_full" : "banner.kernel_stopped");
        }
    } else if (show_user_deg) {
        const uint32_t uerr = g_controller ? g_controller->last_user_start_error() : 0;
        g_degraded_banner_active = true;
        if (uerr != 0) {
            g_degraded_banner_text = trf("banner.user_failed", { { "reason", format_etw_banner_reason(uerr) } });
        } else {
            g_degraded_banner_text = tr("banner.user_stopped");
        }
    } else {
        g_degraded_banner_active = false;
        g_degraded_banner_text.clear();
    }
}

static void update_session_ui_state(GuiSessionState state) {
    GuiSessionState prev_state = g_current_session_state;
    g_current_session_state = state;

    // Play non-blocking synthesized audible confirmation cue if sound cues are enabled
    if (g_sound_cues_enabled) {
        if ((state == GuiSessionState::RUNNING || state == GuiSessionState::DEGRADED_USER_ONLY || state == GuiSessionState::DEGRADED_KERNEL_ONLY) &&
            (prev_state == GuiSessionState::IDLE || prev_state == GuiSessionState::STARTING)) {
            play_capture_sound(true);
        } else if (state == GuiSessionState::IDLE && prev_state != GuiSessionState::IDLE) {
            play_capture_sound(false);
        }
    }

    if (state == GuiSessionState::STARTING || state == GuiSessionState::RUNNING || state == GuiSessionState::DEGRADED_USER_ONLY || state == GuiSessionState::DEGRADED_KERNEL_ONLY) {
        if (g_capture_start_tick == 0) {
            g_capture_start_tick = GetTickCount64();
            g_capture_elapsed_seconds = 0;
            g_session_stutter_count = 0;
            g_session_audio_count = 0;
            g_session_network_count = 0;
            reset_osd_aggregation_state();
            update_metrics_text();
        }
    } else if (state == GuiSessionState::IDLE || state == GuiSessionState::STOPPING) {
        // If capture was manually stopped while actively attached, latch playtime
        if (g_target_attach_tick != 0) {
            g_capture_elapsed_seconds = (GetTickCount64() - g_target_attach_tick) / 1000;
            g_target_attach_tick = 0;
        } else if (g_capture_start_tick != 0 && g_capture_elapsed_seconds == 0 && g_armed_target_name.empty()) {
            // System-wide ("All Processes") manual stop: latch from session start
            g_capture_elapsed_seconds = (GetTickCount64() - g_capture_start_tick) / 1000;
        }
        g_capture_start_tick = 0;
        reset_osd_aggregation_state();
        g_osd_toast.hide();
        update_metrics_text();
    }

    if (g_h_btn_session_summary) {
        EnableWindow(g_h_btn_session_summary, TRUE);
    }

    if (state == GuiSessionState::IDLE) {
        g_is_target_waiting = false;
        g_target_attach_tick = 0;
        g_armed_target_name.clear();
    }

    const bool prev_banner_active = g_degraded_banner_active;
    sync_degraded_banner_from_controller(state);

    switch (state) {
        case GuiSessionState::IDLE:
            EnableWindow(g_h_btn_start, TRUE);
            EnableWindow(g_h_btn_stop, FALSE);
            EnableWindow(g_h_btn_settings, TRUE);
            EnableWindow(g_h_combo_process, TRUE);
            EnableWindow(g_h_btn_browse_target, TRUE);
            break;

        case GuiSessionState::STARTING:
            EnableWindow(g_h_btn_start, FALSE);
            EnableWindow(g_h_btn_stop, FALSE);
            EnableWindow(g_h_btn_settings, FALSE);
            EnableWindow(g_h_combo_process, FALSE);
            EnableWindow(g_h_btn_browse_target, FALSE);
            break;

        case GuiSessionState::RUNNING:
            EnableWindow(g_h_btn_start, FALSE);
            EnableWindow(g_h_btn_stop, TRUE);
            EnableWindow(g_h_btn_settings, FALSE);
            EnableWindow(g_h_combo_process, FALSE);
            EnableWindow(g_h_btn_browse_target, FALSE);
            break;

        case GuiSessionState::DEGRADED_USER_ONLY: {
            EnableWindow(g_h_btn_start, FALSE);
            EnableWindow(g_h_btn_stop, TRUE);
            EnableWindow(g_h_btn_settings, FALSE);
            EnableWindow(g_h_combo_process, FALSE);
            EnableWindow(g_h_btn_browse_target, FALSE);
            break;
        }

        case GuiSessionState::DEGRADED_KERNEL_ONLY: {
            EnableWindow(g_h_btn_start, FALSE);
            EnableWindow(g_h_btn_stop, TRUE);
            EnableWindow(g_h_btn_settings, FALSE);
            EnableWindow(g_h_combo_process, FALSE);
            EnableWindow(g_h_btn_browse_target, FALSE);
            break;
        }

        case GuiSessionState::STOPPING:
            EnableWindow(g_h_btn_start, FALSE);
            EnableWindow(g_h_btn_stop, FALSE);
            EnableWindow(g_h_btn_settings, FALSE);
            EnableWindow(g_h_combo_process, FALSE);
            EnableWindow(g_h_btn_browse_target, FALSE);
            break;
    }

    if (prev_banner_active != g_degraded_banner_active && g_hwnd_main) {
        relayout_main_window();
    }

    update_clear_button_state();
    if (g_h_list_stutters && ListView_GetItemCount(g_h_list_stutters) == 0) {
        InvalidateRect(g_h_list_stutters, NULL, TRUE);
    }
    InvalidateRect(g_hwnd_main, NULL, FALSE);
}

static void latch_armed_target(const GuiConfig& cfg) {
    g_armed_target_name = cfg.target_process_name;
    g_is_target_waiting = (cfg.target_pid == 0 && !cfg.target_process_name.empty());
    g_target_attach_tick = (cfg.target_pid != 0) ? GetTickCount64() : 0;
    g_session_counts_network = cfg.enable_network && (cfg.target_pid != 0 || !cfg.target_process_name.empty());
}

// Auto-fit ListView Column Widths
static void auto_fit_listview_columns(HWND hList, int list_width) {
    if (!hList || list_width <= 0) return;

    const int col_id_w     = scale_dpi(42);
    const int col_time_w   = scale_dpi(105);
    const int col_proc_w   = scale_dpi(145);
    const int col_trig_w   = scale_dpi(175);
    const int col_dur_w    = scale_dpi(105);
    const int col_conf_w   = scale_dpi(90);

    int total_fixed = col_id_w + col_time_w + col_proc_w + col_trig_w + col_dur_w + col_conf_w;
    int scrollbar_w = GetSystemMetrics(SM_CXVSCROLL);
    int col_diag_w = std::max(scale_dpi(200), list_width - total_fixed - scrollbar_w - scale_dpi(4));

    ListView_SetColumnWidth(hList, 0, col_id_w);
    ListView_SetColumnWidth(hList, 1, col_time_w);
    ListView_SetColumnWidth(hList, 2, col_proc_w);
    ListView_SetColumnWidth(hList, 3, col_trig_w);
    ListView_SetColumnWidth(hList, 4, col_dur_w);
    ListView_SetColumnWidth(hList, 5, col_diag_w);
    ListView_SetColumnWidth(hList, 6, col_conf_w);
}

// Layout child controls with strict DPI scaling and dynamic sizing
static void layout_controls(HWND hwnd, int width, int height) {
    int min_w = scale_dpi(1000);
    int min_h = scale_dpi(640);
    if (width < min_w) width = min_w;
    if (height < min_h) height = min_h;

    const int margin = scale_dpi(16);

    // 1. Row 1: Target & Secondary Windows (Y: 0, Height: 46)
    const int hdr_h = scale_dpi(46);
    const int ctrl_h = scale_dpi(26);
    const int ctrl_y = (hdr_h - ctrl_h) / 2;

    int x = margin;
    const int lbl_target_w = scale_dpi(46);
    const int combo_proc_w = scale_dpi(420); // ゲームの名前と窓の題が、途中で切れない幅
    const int btn_browse_w = scale_dpi(70);

    place_child(hwnd, g_h_lbl_target, x, ctrl_y, lbl_target_w, ctrl_h);
    x += lbl_target_w + scale_dpi(8);
    place_child(hwnd, g_h_combo_process, x, ctrl_y + scale_dpi(1), combo_proc_w, scale_dpi(250));
    x += combo_proc_w + scale_dpi(6);
    place_child(hwnd, g_h_btn_browse_target, x, ctrl_y + scale_dpi(1), btn_browse_w, scale_dpi(24));

    const int btn_set_w = scale_dpi(96);
    const int btn_hdr_h = scale_dpi(28);
    const int btn_hdr_y = (hdr_h - btn_hdr_h) / 2;
    const int btn_set_x = width - margin - btn_set_w;
    place_child(hwnd, g_h_btn_settings, btn_set_x, btn_hdr_y, btn_set_w, btn_hdr_h);

    const int btn_sum_w = scale_dpi(135);
    const int btn_sum_x = btn_set_x - scale_dpi(8) - btn_sum_w;
    place_child(hwnd, g_h_btn_session_summary, btn_sum_x, btn_hdr_y, btn_sum_w, btn_hdr_h);

    // 2. Row 2: Capture Actions (left) & Filter + Detection Readout (right)
    const int act_y = hdr_h + scale_dpi(10);
    const int act_h = scale_dpi(28);
    int bx = margin;
    const int btn_w = scale_dpi(76);
    const int btn_gap = scale_dpi(8);

    place_child(hwnd, g_h_btn_start, bx, act_y, btn_w, act_h);
    bx += btn_w + btn_gap;
    place_child(hwnd, g_h_btn_stop, bx, act_y, btn_w, act_h);
    bx += btn_w + btn_gap;
    place_child(hwnd, g_h_btn_clear, bx, act_y, btn_w, act_h);
    bx += btn_w + btn_gap;
    place_child(hwnd, g_h_btn_copy_ai, bx, act_y, scale_dpi(118), act_h);

    const int mode_w = get_trigger_mode_text_width(hwnd);
    const int combo_filter_w = scale_dpi(172);
    const int lbl_sev_w = scale_dpi(40);
    const int sev_combo_x = width - margin - mode_w - scale_dpi(14) - combo_filter_w;
    const int sev_lbl_x = sev_combo_x - scale_dpi(6) - lbl_sev_w;
    place_child(hwnd, g_h_lbl_sev_filter, sev_lbl_x, act_y + scale_dpi(1), lbl_sev_w, ctrl_h);
    place_child(hwnd, g_h_combo_sev_filter, sev_combo_x, act_y + scale_dpi(2), combo_filter_w, scale_dpi(150));

    // 3. Optional Degraded Banner + Stutter Events Table (Full-Bleed) & Diagnostic Inspector
    const int status_bar_h = scale_dpi(26);
    const int degraded_bar_h = g_degraded_banner_active ? scale_dpi(28) : 0;
    const int content_top = act_y + act_h + scale_dpi(10) + degraded_bar_h;
    const int content_bottom = height - status_bar_h;
    const int total_avail = content_bottom - content_top;

    const int min_table_h = scale_dpi(110);
    const int min_insp_h = scale_dpi(150);

    int list_h = (total_avail * 44) / 100;
    if (list_h < min_table_h) list_h = min_table_h;

    place_child(hwnd, g_h_list_stutters, 0, content_top, width, list_h);
    auto_fit_listview_columns(g_h_list_stutters, width);

    // Inspector Section (Full-Bleed Header + Body)
    int insp_y = content_top + list_h;
    int insp_h = content_bottom - insp_y;
    if (insp_h < min_insp_h) insp_h = min_insp_h;

    const int insp_hdr_h = scale_dpi(34);
    const int btn_quick_w = scale_dpi(96);
    const int btn_quick_h = scale_dpi(24);
    const int btn_quick_y = insp_y + (insp_hdr_h - btn_quick_h) / 2;
    const int btn_pair_gap = scale_dpi(4);
    const int group_gap = scale_dpi(10);

    int btn_exp_card_x = width - margin - btn_quick_w;
    int btn_cpy_card_x = btn_exp_card_x - btn_pair_gap - btn_quick_w;
    int btn_exp_json_x = btn_cpy_card_x - group_gap - btn_quick_w;
    int btn_cpy_json_x = btn_exp_json_x - btn_pair_gap - btn_quick_w;

    place_child(hwnd, g_h_btn_export_card, btn_exp_card_x, btn_quick_y, btn_quick_w, btn_quick_h);
    place_child(hwnd, g_h_btn_copy_card, btn_cpy_card_x, btn_quick_y, btn_quick_w, btn_quick_h);
    place_child(hwnd, g_h_btn_export, btn_exp_json_x, btn_quick_y, btn_quick_w, btn_quick_h);
    place_child(hwnd, g_h_btn_copy, btn_cpy_json_x, btn_quick_y, btn_quick_w, btn_quick_h);

    place_child(hwnd, g_h_edit_inspector, 0, insp_y + insp_hdr_h, width, insp_h - insp_hdr_h);
    sync_inspector_scrollbar(g_h_edit_inspector);
    rewrap_inspector_if_needed();
}

// 窓の大きさと、スクロールの範囲に合わせて、部品を置き直す
static void layout_main_window(HWND hwnd) {
    scroll_view_set_content(hwnd, scale_dpi(MAIN_BASE_CLIENT_W), scale_dpi(MAIN_BASE_CLIENT_H));
    const ScrollState view = scroll_view_state(hwnd);
    layout_controls(hwnd, view.width, view.height);
}

static constexpr const char* LIST_COLUMN_KEYS[] = {
    "list.col_id", "list.col_time", "list.col_target", "list.col_reason", "list.col_duration", "list.col_cause", "list.col_confidence"
};

static constexpr const char* SEVERITY_FILTER_KEYS[] = { "main.show_all", "main.show_noticeable", "main.show_severe" };

// 言語を変更した時に、画面の文を全部付け直す
static void apply_language_to_main_window() {
    if (!g_hwnd_main || !IsWindow(g_hwnd_main)) return;
    auto relabel = [](HWND control, const char* key) {
        if (!control) return;
        SetWindowTextW(control, tr(key));
        InvalidateRect(control, nullptr, TRUE);
    };
    SetWindowTextW(g_hwnd_main, tr("app.window_title"));
    relabel(g_h_lbl_target, "main.target");
    relabel(g_h_btn_browse_target, "main.browse");
    relabel(g_h_btn_session_summary, "main.summary");
    relabel(g_h_btn_settings, "main.settings");
    relabel(g_h_btn_start, "main.start");
    relabel(g_h_btn_stop, "main.stop");
    relabel(g_h_btn_clear, "main.clear");
    relabel(g_h_btn_copy_ai, "main.copy_ai");
    relabel(g_h_lbl_sev_filter, "main.show");
    relabel(g_h_btn_copy, "main.copy_record");
    relabel(g_h_btn_export, "main.save_record");
    relabel(g_h_btn_copy_card, "main.copy_image");
    relabel(g_h_btn_export_card, "main.save_image");

    if (g_h_combo_sev_filter) {
        const LRESULT sel = SendMessageW(g_h_combo_sev_filter, CB_GETCURSEL, 0, 0);
        SendMessageW(g_h_combo_sev_filter, CB_RESETCONTENT, 0, 0);
        for (const char* key : SEVERITY_FILTER_KEYS) {
            SendMessageW(g_h_combo_sev_filter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr(key)));
        }
        SendMessageW(g_h_combo_sev_filter, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
    }
    for (size_t i = 0; i < std::size(LIST_COLUMN_KEYS); ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT;
        col.pszText = const_cast<LPWSTR>(tr(LIST_COLUMN_KEYS[i]));
        ListView_SetColumn(g_h_list_stutters, static_cast<int>(i), &col);
    }
    relabel_process_combo();
    sync_degraded_banner_from_controller(g_current_session_state);
    update_severity_filter_tooltip();
    update_metrics_text();
    refresh_stutter_listview();
    update_inspector(g_selected_stutter_index);
    layout_main_window(g_hwnd_main);
    InvalidateRect(g_hwnd_main, nullptr, TRUE);
}

// Window Procedure
LRESULT CALLBACK MainWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == show_in_front_message() && uMsg != 0) return show_in_front(hwnd); // もう一度起動した時

    switch (uMsg) {
        // INTENTIONAL DESIGN DECISION: Fixed Window Dimensions
        // The GUI uses a carefully crafted, high-density dashboard layout. Window resizing is 
        // deliberately locked to the exact DPI- and UI-scale-adjusted base size (1020x660 @ 96 DPI, 1.0x)
        // using ptMinTrackSize and ptMaxTrackSize to prevent layout distortion and maintain pixel-perfect aesthetics.
        case WM_GETMINMAXINFO: {
            LPMINMAXINFO mmi = (LPMINMAXINFO)lParam;
            UINT dpi = GetDpiForWindow(hwnd);
            if (dpi == 0) dpi = 96;
            int base_w = scale_px(MAIN_BASE_CLIENT_W, dpi);
            int base_h = scale_px(MAIN_BASE_CLIENT_H, dpi);
            RECT rc = { 0, 0, base_w, base_h };
            DWORD dwStyle = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
            DWORD dwExStyle = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            const SIZE fit = fit_window_size(rc.right, rc.bottom, dwStyle, dwExStyle, dpi, work_area_of(hwnd));
            int win_w = fit.cx;
            int win_h = fit.cy;
            mmi->ptMinTrackSize.x = win_w;
            mmi->ptMinTrackSize.y = win_h;
            mmi->ptMaxTrackSize.x = win_w;
            mmi->ptMaxTrackSize.y = win_h;
            return 0;
        }

        case WM_LBUTTONDOWN: {
            if (GetFocus() != hwnd) {
                SetFocus(hwnd);
            }
            break;
        }

        case WM_ERASEBKGND:
            return 1; // Double buffering handled cleanly in WM_PAINT

        case WM_CREATE: {
            g_hwnd_main = hwnd;
            apply_window_dark_titlebar(hwnd);
            apply_control_dark_theme(hwnd);

            // Initialize GDI Theme Cache
            g_theme.init();

            // Initialize DPI and Fonts
            UINT init_dpi = GetDpiForWindow(hwnd);
            if (init_dpi == 0) init_dpi = 96;
            update_fonts_for_dpi(init_dpi);

            g_controller = std::make_unique<GuiController>(hwnd);

            // Header Settings Button
            g_h_btn_settings = CreateWindowExW(0, L"BUTTON", tr("main.settings"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_SETTINGS, NULL, NULL);
            SetPropW(g_h_btn_settings, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::SecondarySlate));
            SendMessageW(g_h_btn_settings, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
            SetPropW(g_h_btn_settings, L"OnHeader", reinterpret_cast<HANDLE>(1));
            SetWindowSubclass(g_h_btn_settings, DarkButtonSubclassProc, IDC_BTN_SETTINGS, 0);

            // Header Session Summary Button
            g_h_btn_session_summary = CreateWindowExW(0, L"BUTTON", tr("main.summary"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_SESSION_SUMMARY, NULL, NULL);
            SetPropW(g_h_btn_session_summary, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::SecondarySlate));
            SetPropW(g_h_btn_session_summary, L"OnHeader", reinterpret_cast<HANDLE>(1));
            SendMessageW(g_h_btn_session_summary, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
            SetWindowSubclass(g_h_btn_session_summary, DarkButtonSubclassProc, IDC_BTN_SESSION_SUMMARY, 0);

            // Configuration Controls
            g_h_lbl_target = CreateWindowExW(0, L"STATIC", tr("main.target"), WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd, NULL, NULL, NULL);
            SendMessageW(g_h_lbl_target, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
            apply_control_dark_theme(g_h_lbl_target);

            g_h_combo_process = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, scale_dpi(185), scale_dpi(250), hwnd, (HMENU)(INT_PTR)IDC_COMBO_PROCESS, NULL, NULL);
            SetPropW(g_h_combo_process, L"OnHeader", reinterpret_cast<HANDLE>(1));
            SendMessageW(g_h_combo_process, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
            SendMessageW(g_h_combo_process, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_dpi(20));
            SendMessageW(g_h_combo_process, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_dpi(22));
            SendMessageW(g_h_combo_process, CB_SETMINVISIBLE, 10, 0);
            apply_control_dark_theme(g_h_combo_process);
            SetWindowSubclass(g_h_combo_process, DarkComboSubclassProc, 0, 0);

            // Browse Target Button
            g_h_btn_browse_target = CreateWindowExW(0, L"BUTTON", tr("main.browse"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_BROWSE_TARGET, NULL, NULL);
            SetPropW(g_h_btn_browse_target, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::SecondarySlate));
            SetPropW(g_h_btn_browse_target, L"OnHeader", reinterpret_cast<HANDLE>(1));
            SendMessageW(g_h_btn_browse_target, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
            SetWindowSubclass(g_h_btn_browse_target, DarkButtonSubclassProc, IDC_BTN_BROWSE_TARGET, 0);

            // Action Buttons
            g_h_btn_start = CreateWindowExW(0, L"BUTTON", tr("main.start"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_START, NULL, NULL);
            SetPropW(g_h_btn_start, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::PrimaryEmerald));

            g_h_btn_stop = CreateWindowExW(0, L"BUTTON", tr("main.stop"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_STOP, NULL, NULL);
            SetPropW(g_h_btn_stop, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::DangerRed));
            EnableWindow(g_h_btn_stop, FALSE);

            g_h_btn_clear = CreateWindowExW(0, L"BUTTON", tr("main.clear"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_CLEAR, NULL, NULL);
            SetPropW(g_h_btn_clear, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::SecondarySlate));
            EnableWindow(g_h_btn_clear, FALSE);

            // 日本語版で足した物。アプリを閉じる前の記録もコピーできるので、いつでも押せる
            g_h_btn_copy_ai = CreateWindowExW(0, L"BUTTON", tr("main.copy_ai"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_COPY_AI, NULL, NULL);
            SetPropW(g_h_btn_copy_ai, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::PrimaryBlue));

            // Severity Filter Combobox (Positioned on Configuration Card)
            g_h_lbl_sev_filter = CreateWindowExW(0, L"STATIC", tr("main.show"), WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd, NULL, NULL, NULL);
            SendMessageW(g_h_lbl_sev_filter, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
            apply_control_dark_theme(g_h_lbl_sev_filter);

            g_h_combo_sev_filter = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, scale_dpi(160), scale_dpi(150), hwnd, (HMENU)(INT_PTR)IDC_COMBO_SEVERITY_FILTER, NULL, NULL);
            SendMessageW(g_h_combo_sev_filter, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
            SendMessageW(g_h_combo_sev_filter, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_dpi(20));
            SendMessageW(g_h_combo_sev_filter, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_dpi(22));
            for (const char* key : SEVERITY_FILTER_KEYS) {
                SendMessageW(g_h_combo_sev_filter, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr(key)));
            }
            int sev_idx = 1;
            if (g_settings_config.list_severity_filter == ReportSeverity::ALL) sev_idx = 0;
            else if (g_settings_config.list_severity_filter == ReportSeverity::DANGER) sev_idx = 2;
            SendMessageW(g_h_combo_sev_filter, CB_SETCURSEL, sev_idx, 0);
            apply_control_dark_theme(g_h_combo_sev_filter);
            SetWindowSubclass(g_h_combo_sev_filter, DarkComboSubclassProc, IDC_COMBO_SEVERITY_FILTER, 0);

            g_h_sev_tooltip = CreateWindowExW(
                WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                hwnd, NULL, reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE)), NULL);
            if (g_h_sev_tooltip) {
                SendMessageW(g_h_sev_tooltip, TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(scale_dpi(360)));
                TOOLINFOW ti{};
                ti.cbSize = sizeof(ti);
                ti.uFlags = TTF_SUBCLASS | TTF_IDISHWND;
                ti.hwnd = hwnd;
                ti.uId = reinterpret_cast<UINT_PTR>(g_h_combo_sev_filter);
                ti.lpszText = LPSTR_TEXTCALLBACKW;
                SendMessageW(g_h_sev_tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
                ti.uId = reinterpret_cast<UINT_PTR>(g_h_btn_copy_ai);
                SendMessageW(g_h_sev_tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
            }

            // Inspector Header Action Buttons
            g_h_btn_copy_card = CreateWindowExW(0, L"BUTTON", tr("main.copy_image"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_COPY_CARD, NULL, NULL);
            SetPropW(g_h_btn_copy_card, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::QuickAction));
            SetPropW(g_h_btn_copy_card, L"OnHeader", reinterpret_cast<HANDLE>(1));
            EnableWindow(g_h_btn_copy_card, FALSE);

            g_h_btn_export_card = CreateWindowExW(0, L"BUTTON", tr("main.save_image"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_EXPORT_CARD, NULL, NULL);
            SetPropW(g_h_btn_export_card, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::QuickAction));
            SetPropW(g_h_btn_export_card, L"OnHeader", reinterpret_cast<HANDLE>(1));
            EnableWindow(g_h_btn_export_card, FALSE);

            g_h_btn_copy = CreateWindowExW(0, L"BUTTON", tr("main.copy_record"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_COPY_JSON, NULL, NULL);
            SetPropW(g_h_btn_copy, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::QuickAction));
            SetPropW(g_h_btn_copy, L"OnHeader", reinterpret_cast<HANDLE>(1));
            EnableWindow(g_h_btn_copy, FALSE);

            g_h_btn_export = CreateWindowExW(0, L"BUTTON", tr("main.save_record"), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_BTN_EXPORT_JSON, NULL, NULL);
            SetPropW(g_h_btn_export, L"BtnStyle", reinterpret_cast<HANDLE>(BtnStyle::QuickAction));
            SetPropW(g_h_btn_export, L"OnHeader", reinterpret_cast<HANDLE>(1));
            EnableWindow(g_h_btn_export, FALSE);

            SetWindowSubclass(g_h_btn_start, DarkButtonSubclassProc, IDC_BTN_START, 0);
            SetWindowSubclass(g_h_btn_stop, DarkButtonSubclassProc, IDC_BTN_STOP, 0);
            SetWindowSubclass(g_h_btn_clear, DarkButtonSubclassProc, IDC_BTN_CLEAR, 0);
            SetWindowSubclass(g_h_btn_copy_ai, DarkButtonSubclassProc, IDC_BTN_COPY_AI, 0);
            SetWindowSubclass(g_h_btn_copy_card, DarkButtonSubclassProc, IDC_BTN_COPY_CARD, 0);
            SetWindowSubclass(g_h_btn_export_card, DarkButtonSubclassProc, IDC_BTN_EXPORT_CARD, 0);
            SetWindowSubclass(g_h_btn_copy, DarkButtonSubclassProc, IDC_BTN_COPY_JSON, 0);
            SetWindowSubclass(g_h_btn_export, DarkButtonSubclassProc, IDC_BTN_EXPORT_JSON, 0);

            HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
            if (!g_osd_toast.create(hInst)) {
                OutputDebugStringA("[STUTTOMETER] Warning: Failed to create OsdToast window.\n");
            }

            // Stutter Events ListView (LVS_EX_DOUBLEBUFFER: High throughput, flicker-free)
            g_h_list_stutters = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS | WS_VSCROLL, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_LIST_STUTTERS, NULL, NULL);
            SendMessageW(g_h_list_stutters, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
            apply_control_dark_theme(g_h_list_stutters);
            SetWindowSubclass(g_h_list_stutters, ListViewSubclassProc, IDC_LIST_STUTTERS, 0);

            ListView_SetBkColor(g_h_list_stutters, COLOR_LIST_BG);
            ListView_SetTextBkColor(g_h_list_stutters, COLOR_LIST_BG);
            ListView_SetTextColor(g_h_list_stutters, COLOR_TEXT_PRI);
            ListView_SetExtendedListViewStyle(g_h_list_stutters, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

            g_h_list_header = ListView_GetHeader(g_h_list_stutters);
            if (g_h_list_header) {
                apply_control_dark_theme(g_h_list_header);
                SetWindowSubclass(g_h_list_header, HeaderSubclassProc, 0, 0);
            }

            struct ColumnDef {
                int fmt;
                int width_px;
            };
            ColumnDef cols[] = {
                { LVCFMT_CENTER, scale_dpi(42) },
                { LVCFMT_LEFT,   scale_dpi(105) },
                { LVCFMT_LEFT,   scale_dpi(145) },
                { LVCFMT_LEFT,   scale_dpi(175) },
                { LVCFMT_LEFT,   scale_dpi(105) },
                { LVCFMT_LEFT,   scale_dpi(280) },
                { LVCFMT_LEFT,   scale_dpi(90) }
            };
            static_assert(std::size(cols) == std::size(LIST_COLUMN_KEYS));

            for (size_t i = 0; i < std::size(cols); ++i) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
                col.fmt = cols[i].fmt;
                col.cx = cols[i].width_px;
                col.pszText = const_cast<LPWSTR>(tr(LIST_COLUMN_KEYS[i]));
                ListView_InsertColumn(g_h_list_stutters, static_cast<int>(i), &col);
            }

            // Inspector Multi-line Viewer (Clean High-Contrast Monospace Dark Pane)
            g_h_edit_inspector = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_EDIT_INSPECTOR, NULL, NULL);
            SendMessageW(g_h_edit_inspector, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
            apply_control_dark_theme(g_h_edit_inspector);
            SetWindowSubclass(g_h_edit_inspector, ReportInspectorSubclassProc, IDC_EDIT_INSPECTOR, 0);

            // Persistent user configuration was loaded in wWinMain prior to window sizing
            update_severity_filter_tooltip();
            update_metrics_text();

            // Register Hotkey with loaded configuration
            UnregisterHotKey(hwnd, ID_HOTKEY_TOGGLE_CAPTURE);
            if (!RegisterHotKey(hwnd, ID_HOTKEY_TOGGLE_CAPTURE, g_hotkey_mods | MOD_NOREPEAT, g_hotkey_vk)) {
                append_engine_log(L"[WARN] Hotkey " + format_hotkey_display(g_hotkey_mods, g_hotkey_vk) + L" is in use by another application.");
            }

            layout_main_window(hwnd);

            update_inspector(-1);
            g_controller->enumerate_graphical_processes_async();
            return 0;
        }

        case WM_SIZE: {
            if (wParam == SIZE_MINIMIZED) return 0;
            layout_main_window(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        // 窓が画面に収まらない時のスクロール
        case WM_VSCROLL:
        case WM_HSCROLL:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            if (scroll_view_on_message(hwnd, uMsg, wParam, lParam)) return 0;
            break;

        case WM_DRAWITEM: {
            LPDRAWITEMSTRUCT pdis = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
            if (pdis->CtlType == ODT_BUTTON) {
                draw_custom_button(pdis);
                return TRUE;
            }
            break;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);

            // 中身の全体を描いてから、スクロールした分だけずらして写す
            const ScrollState view = scroll_view_state(hwnd);
            int width = view.width;
            int height = view.height;
            RECT client_rc = { 0, 0, width, height };
            OffsetRect(&ps.rcPaint, view.x, view.y);

            MemoryPaintDC mem_dc(hdc, width, height, view.x, view.y);
            HBRUSH old_br = static_cast<HBRUSH>(GetCurrentObject(mem_dc, OBJ_BRUSH));
            HFONT old_font = static_cast<HFONT>(GetCurrentObject(mem_dc, OBJ_FONT));
            HPEN old_pen = static_cast<HPEN>(GetCurrentObject(mem_dc, OBJ_PEN));

            RECT dummy{};

            // 1. Fill Main Canvas Background
            FillRect(mem_dc, &client_rc, g_theme.br_bg);

            // 2. Top Header Strip (Y: 0 to 48)
            // 1. Row 1: Unified Header/Config Band (Y: 0, Height: 46)
            const int hdr_h = scale_dpi(46);
            RECT header_rc = { 0, 0, width, hdr_h };
            if (IntersectRect(&dummy, &header_rc, &ps.rcPaint)) {
                FillRect(mem_dc, &header_rc, g_theme.br_header);

                SelectObject(mem_dc, g_theme.pen_header_border);
                MoveToEx(mem_dc, 0, hdr_h - 1, NULL);
                LineTo(mem_dc, width, hdr_h - 1);
            }

            // Row 2 right: Plain-text Detection Preset Readout (on COLOR_BG)
            RECT text_mode_rc = get_trigger_mode_text_rect(hwnd, width);
            if (IntersectRect(&dummy, &text_mode_rc, &ps.rcPaint)) {
                std::wstring mode_status_text = get_trigger_mode_text();
                SetBkMode(mem_dc, TRANSPARENT);
                SelectObject(mem_dc, g_font_ui_bold);
                SetTextColor(mem_dc, COLOR_TEXT_MUTED);
                DrawTextW(mem_dc, mode_status_text.c_str(), -1, &text_mode_rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }

            // Optional Degraded Mode Warning Strip above Stutter ListView
            if (g_degraded_banner_active && !g_degraded_banner_text.empty()) {
                const int bar_top = scale_dpi(46) + scale_dpi(10) + scale_dpi(28) + scale_dpi(10);
                const int bar_h = scale_dpi(28);
                RECT warn_rc = { 0, bar_top, width, bar_top + bar_h };
                if (IntersectRect(&dummy, &warn_rc, &ps.rcPaint)) {
                    FillRect(mem_dc, &warn_rc, g_theme.br_warn_banner);
                    RECT accent_rc = { 0, bar_top, scale_dpi(4), bar_top + bar_h };
                    FillRect(mem_dc, &accent_rc, g_theme.br_warn_accent);

                    SelectObject(mem_dc, g_theme.pen_warn_banner);
                    MoveToEx(mem_dc, 0, bar_top, NULL);
                    LineTo(mem_dc, width, bar_top);
                    MoveToEx(mem_dc, 0, bar_top + bar_h - 1, NULL);
                    LineTo(mem_dc, width, bar_top + bar_h - 1);

                    SetBkMode(mem_dc, TRANSPARENT);
                    SelectObject(mem_dc, g_font_ui_bold);
                    SetTextColor(mem_dc, COLOR_ACCENT_AMB);
                    RECT icon_rc = { scale_dpi(12), bar_top, scale_dpi(34), bar_top + bar_h };
                    DrawTextW(mem_dc, L"[!]", -1, &icon_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

                    SelectObject(mem_dc, g_font_ui);
                    SetTextColor(mem_dc, COLOR_TEXT_BRIGHT);
                    RECT msg_rc = { scale_dpi(36), bar_top, width - scale_dpi(12), bar_top + bar_h };
                    DrawTextW(mem_dc, g_degraded_banner_text.c_str(), -1, &msg_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                }
            }

            // 2. Diagnostic Report Inspector Header Band (Full-Bleed, Title Case)
            RECT inspector_rect;
            GetWindowRect(g_h_edit_inspector, &inspector_rect);
            POINT pt_insp = { inspector_rect.left, inspector_rect.top };
            ScreenToClient(hwnd, &pt_insp);
            pt_insp.x += view.x;
            pt_insp.y += view.y;

            int insp_hdr_top = pt_insp.y - scale_dpi(34);
            RECT insp_hdr_rc = { 0, insp_hdr_top, width, pt_insp.y };

            if (IntersectRect(&dummy, &insp_hdr_rc, &ps.rcPaint)) {
                FillRect(mem_dc, &insp_hdr_rc, g_theme.br_header);

                SelectObject(mem_dc, g_theme.pen_header_border);
                MoveToEx(mem_dc, 0, insp_hdr_top, NULL);
                LineTo(mem_dc, width, insp_hdr_top);
                MoveToEx(mem_dc, 0, pt_insp.y - 1, NULL);
                LineTo(mem_dc, width, pt_insp.y - 1);

                SetBkMode(mem_dc, TRANSPARENT);
                SelectObject(mem_dc, g_font_ui_bold);

                std::wstring insp_label = tr("detail.header");
                if (g_selected_stutter_index >= 0 && g_selected_stutter_index < static_cast<int>(g_stutters.size())) {
                    const auto& hdr_rec = g_stutters[g_selected_stutter_index];
                    insp_label = trf(hdr_rec.report && hdr_rec.report->network ? "detail.network_header" : "detail.header_item", {
                        { "id", hdr_rec.id },
                        { "name", ui::part_name(hdr_rec.process_name) } });
                }

                // Calculate action buttons start boundary matching layout_controls (4 buttons x 96px + gaps)
                const int quick_total_w = scale_dpi(16) + 4 * scale_dpi(96) + 2 * scale_dpi(4) + scale_dpi(10);
                int quick_start_x = width - quick_total_w;
                int first_badge_left = quick_start_x;

                if (g_selected_stutter_index >= 0 && g_selected_stutter_index < static_cast<int>(g_stutters.size())) {
                    const auto& rec = g_stutters[g_selected_stutter_index];
                    std::wstring tag_text = ui::attribution_name(rec.report ? rec.report->attribution : AttributionTag::UNKNOWN);
                    COLORREF tag_color = get_attribution_color(rec.report ? rec.report->attribution : AttributionTag::UNKNOWN);

                    std::wstring conf_text = trf("detail.badge_confidence", { { "percent", rec.confidence * 100.0, 1 } });
                    COLORREF conf_color = COLOR_TEXT_LABEL;

                    std::wstring frames_text = trf("detail.badge_frames", { { "count", rec.report ? rec.report->frame_timeline.size() : size_t{0} } });

                    RECT rc_calc{};
                    DrawTextW(mem_dc, tag_text.c_str(), -1, &rc_calc, DT_CALCRECT | DT_SINGLELINE);
                    int w_tag = (rc_calc.right - rc_calc.left) + scale_dpi(16);

                    rc_calc = {0, 0, 0, 0};
                    DrawTextW(mem_dc, conf_text.c_str(), -1, &rc_calc, DT_CALCRECT | DT_SINGLELINE);
                    int w_conf = (rc_calc.right - rc_calc.left) + scale_dpi(16);

                    const bool shows_frames = !(rec.report && rec.report->network); // 通信の記録には、フレームが無い
                    rc_calc = {0, 0, 0, 0};
                    DrawTextW(mem_dc, frames_text.c_str(), -1, &rc_calc, DT_CALCRECT | DT_SINGLELINE);
                    int w_frames = shows_frames ? (rc_calc.right - rc_calc.left) + scale_dpi(16) : 0;

                    int badge_h = scale_dpi(22);
                    int badge_y = insp_hdr_top + (scale_dpi(34) - badge_h) / 2;
                    int gap_b = scale_dpi(6);
                    int total_b_w = w_tag + gap_b + w_conf + (shows_frames ? gap_b + w_frames : 0);

                    first_badge_left = quick_start_x - scale_dpi(14) - total_b_w;

                    int cur_bx = first_badge_left;
                    SelectObject(mem_dc, g_theme.br_badge);
                    SelectObject(mem_dc, g_theme.pen_badge_border);
                    if (shows_frames) {
                        RECT b_frames_rc = { cur_bx, badge_y, cur_bx + w_frames, badge_y + badge_h };
                        RoundRect(mem_dc, b_frames_rc.left, b_frames_rc.top, b_frames_rc.right, b_frames_rc.bottom, scale_dpi(4), scale_dpi(4));
                        SetTextColor(mem_dc, COLOR_TEXT_MUTED);
                        DrawTextW(mem_dc, frames_text.c_str(), -1, &b_frames_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                        cur_bx += w_frames + gap_b;
                    }

                    RECT b_conf_rc = { cur_bx, badge_y, cur_bx + w_conf, badge_y + badge_h };
                    RoundRect(mem_dc, b_conf_rc.left, b_conf_rc.top, b_conf_rc.right, b_conf_rc.bottom, scale_dpi(4), scale_dpi(4));
                    SetTextColor(mem_dc, conf_color);
                    DrawTextW(mem_dc, conf_text.c_str(), -1, &b_conf_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                    cur_bx += w_conf + gap_b;

                    RECT b_tag_rc = { cur_bx, badge_y, cur_bx + w_tag, badge_y + badge_h };
                    RoundRect(mem_dc, b_tag_rc.left, b_tag_rc.top, b_tag_rc.right, b_tag_rc.bottom, scale_dpi(4), scale_dpi(4));
                    SetTextColor(mem_dc, tag_color);
                    DrawTextW(mem_dc, tag_text.c_str(), -1, &b_tag_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }

                const int insp_text_right = (std::max<int>)(scale_dpi(16), first_badge_left - scale_dpi(10));
                RECT insp_hdr_text_rc = { scale_dpi(16), insp_hdr_top, insp_text_right, pt_insp.y };
                SetTextColor(mem_dc, COLOR_TEXT_LABEL);
                DrawTextW(mem_dc, insp_label.c_str(), -1, &insp_hdr_text_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }

            // 3. Bottom Status Bar (1-word status dot on left, live telemetry on right)
            RECT status_bar_rc = get_status_bar_rect(width, height);
            if (IntersectRect(&dummy, &status_bar_rc, &ps.rcPaint)) {
                FillRect(mem_dc, &status_bar_rc, g_theme.br_input);

                SelectObject(mem_dc, g_theme.pen_header_border);
                MoveToEx(mem_dc, 0, status_bar_rc.top, NULL);
                LineTo(mem_dc, width, status_bar_rc.top);

                SetBkMode(mem_dc, TRANSPARENT);

                COLORREF dot_color = COLOR_TEXT_MUTED;
                if (g_is_target_waiting) {
                    dot_color = RGB(245, 158, 11);
                } else if (g_current_session_state == GuiSessionState::RUNNING) {
                    dot_color = COLOR_ACCENT_EMERALD;
                } else if (g_degraded_banner_active ||
                           g_current_session_state == GuiSessionState::DEGRADED_USER_ONLY ||
                           g_current_session_state == GuiSessionState::DEGRADED_KERNEL_ONLY ||
                           g_current_session_state == GuiSessionState::STARTING ||
                           g_current_session_state == GuiSessionState::STOPPING) {
                    dot_color = COLOR_ACCENT_AMB;
                }

                const int dot_x = scale_dpi(16);
                const int dot_w = scale_dpi(12);
                SelectObject(mem_dc, g_font_ui_bold);
                SetTextColor(mem_dc, dot_color);
                RECT dot_rc = { dot_x, status_bar_rc.top, dot_x + dot_w, status_bar_rc.bottom };
                DrawTextW(mem_dc, L"\u25CF", -1, &dot_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                std::wstring status_bar_text = get_status_bar_text();
                SetTextColor(mem_dc, COLOR_TEXT_LABEL);
                RECT st_rc = { dot_x + dot_w + scale_dpi(4), status_bar_rc.top, width / 2, status_bar_rc.bottom };
                DrawTextW(mem_dc, status_bar_text.c_str(), -1, &st_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

                SelectObject(mem_dc, g_font_ui);
                SetTextColor(mem_dc, COLOR_TEXT_MUTED);
                RECT metrics_rc = { width / 2, status_bar_rc.top, width - scale_dpi(16), status_bar_rc.bottom };
                DrawTextW(mem_dc, g_metrics_text.c_str(), -1, &metrics_rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }

            SelectObject(mem_dc, old_pen);
            SelectObject(mem_dc, old_font);
            SelectObject(mem_dc, old_br);

            mem_dc.blit();

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_ACTIVATEAPP: {
            if (g_controller) {
                if (wParam /* activating */) {
                    if (g_controller->is_capturing()) {
                        g_controller->notify_gui_activated();
                    } else {
                        static auto last_scan = std::chrono::steady_clock::now();
                        auto now = std::chrono::steady_clock::now();
                        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scan).count() > 1500) {
                            last_scan = now;
                            g_controller->enumerate_graphical_processes_async();
                        }
                    }
                } else if (g_controller->is_capturing()) {
                    g_controller->notify_gui_deactivated();
                }
            }
            break;
        }

        case WM_COMMAND: {
            int wmId = LOWORD(wParam);
            int wmEvent = HIWORD(wParam);

            if ((HWND)lParam == g_h_combo_process && wmEvent == CBN_SELCHANGE) {
                InvalidateRect((HWND)lParam, NULL, TRUE);
            }

            switch (wmId) {
                case IDC_BTN_SESSION_SUMMARY: {
                    if (g_controller) {
                        ShowBenchmarkView(hwnd, g_controller->get_session_benchmark(), []() {
                            return g_controller && g_controller->is_capturing();
                        }, []() {
                            return g_controller ? g_controller->pc_info_text(read_gui_config()) : std::wstring();
                        });
                        if (!IsWindow(hwnd)) return 0;
                    }
                    break;
                }

                case IDC_BTN_SETTINGS: {
                    if (g_controller && g_controller->is_busy()) break;
                    const uint32_t language_before = i18n::generation();
                    ShowSettingsDialog(hwnd);
                    if (!IsWindow(hwnd)) return 0;
                    if (i18n::generation() != language_before) {
                        update_fonts_for_dpi(GetDpiForWindow(hwnd));
                        apply_language_to_main_window();
                    }
                    update_severity_filter_tooltip();
                    if (g_h_sev_tooltip) {
                        SendMessageW(g_h_sev_tooltip, TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(scale_dpi(360)));
                    }
                    update_metrics_text();
                    refresh_stutter_listview();
                    update_inspector(g_selected_stutter_index);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;
                }

                case IDC_BTN_START: {
                    auto cfg = read_gui_config();
                    latch_armed_target(cfg);
                    if (!g_controller->start_session_async(cfg)) {
                        MessageBoxW(hwnd, tr("main.already_text"), tr("main.already_title"), MB_OK | MB_ICONINFORMATION);
                    }
                    break;
                }

                case IDC_BTN_STOP: {
                    g_controller->stop_session_async();
                    break;
                }

                case IDC_BTN_CLEAR: {
                    clear_stutter_history();
                    break;
                }

                case IDC_BTN_COPY_AI: {
                    copy_for_ai(hwnd);
                    break;
                }

                case IDC_BTN_EXPORT_JSON: {
                    export_session_bundle(hwnd);
                    break;
                }

                case IDC_BTN_COPY_JSON: {
                    copy_session_bundle(hwnd);
                    break;
                }

                case IDC_BTN_EXPORT_CARD: {
                    export_selected_report_card(hwnd);
                    break;
                }

                case IDC_BTN_COPY_CARD: {
                    copy_selected_report_card(hwnd);
                    break;
                }

                case IDC_BTN_BROWSE_TARGET: {
                    IFileOpenDialog* pDlg = nullptr;
                    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                                  IID_PPV_ARGS(&pDlg));
                    if (SUCCEEDED(hr)) {
                        DWORD opts = 0;
                        if (SUCCEEDED(pDlg->GetOptions(&opts))) {
                            pDlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
                        }
                        COMDLG_FILTERSPEC filters[] = {
                            { tr("file.exe"), L"*.exe" },
                            { tr("file.all"), L"*.*" }
                        };
                        pDlg->SetFileTypes(ARRAYSIZE(filters), filters);
                        pDlg->SetTitle(tr("file.exe_title"));

                        struct BrowseDialogGuard {
                            bool& flag;
                            explicit BrowseDialogGuard(bool& f) noexcept : flag(f) { flag = true; }
                            ~BrowseDialogGuard() noexcept { flag = false; }
                        } browse_guard(g_browse_dialog_open);
                        if (SUCCEEDED(pDlg->Show(hwnd))) {
                            if (!IsWindow(hwnd)) {
                                pDlg->Release();
                                return 0;
                            }
                            IShellItem* pItem = nullptr;
                            if (SUCCEEDED(pDlg->GetResult(&pItem))) {
                                PWSTR pszPath = nullptr;
                                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath))) {
                                    std::filesystem::path p(pszPath);
                                    g_browsed_target_process_name = utf16_to_utf8(p.filename().wstring());
                                    CoTaskMemFree(pszPath);

                                    // Persist immediately on explicit browse action so the armed target survives
                                    // even if the user exits before starting or changing other settings.
                                    save_user_settings();

                                    // Re-run process enumeration so the combo picks up the browsed target
                                    // (either matching an already-running instance or inserting the synthetic entry).
                                    if (g_controller && !g_controller->is_capturing()) {
                                        g_controller->enumerate_graphical_processes_async();
                                    }

                                    // Synchronously update combo selection immediately so the user sees it selected
                                    if (g_h_combo_process && IsWindow(g_h_combo_process)) {
                                        std::wstring browsed_w = utf8_to_wstring(g_browsed_target_process_name);
                                        int match_idx = CB_ERR;
                                        int count = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0));
                                        for (int i = 0; i < count; ++i) {
                                            LPARAM data = SendMessageW(g_h_combo_process, CB_GETITEMDATA, i, 0);
                                            if (data >= 0 && data < static_cast<LPARAM>(g_cached_processes.size())) {
                                                if (_wcsicmp(g_cached_processes[data].name.c_str(), browsed_w.c_str()) == 0) {
                                                    match_idx = i;
                                                    break;
                                                }
                                            } else if (data == -2) {
                                                // Existing synthetic entry
                                                SendMessageW(g_h_combo_process, CB_DELETESTRING, i, 0);
                                                --count;
                                                --i;
                                            }
                                        }
                                        if (match_idx != CB_ERR) {
                                            SendMessageW(g_h_combo_process, CB_SETCURSEL, match_idx, 0);
                                        } else {
                                            // Insert synthetic entry right after "All Processes" (index 1)
                                            int ins_idx = static_cast<int>(SendMessageW(g_h_combo_process, CB_INSERTSTRING, 1,
                                                reinterpret_cast<LPARAM>(browsed_w.c_str())));
                                            SendMessageW(g_h_combo_process, CB_SETITEMDATA, ins_idx, static_cast<LPARAM>(-2));
                                            SendMessageW(g_h_combo_process, CB_SETCURSEL, ins_idx, 0);
                                        }
                                        InvalidateRect(g_h_combo_process, NULL, TRUE);
                                    }

                                    auto cfg = read_gui_config();
                                    if (g_controller) {
                                        g_controller->update_target_filter(cfg.target_pid, cfg.target_process_name);
                                    }
                                }
                                pItem->Release();
                            }
                        }
                        pDlg->Release();
                    }
                    break;
                }

                case IDC_COMBO_PROCESS: {
                    if (wmEvent == CBN_SELCHANGE) {
                        int sel = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0));
                        LPARAM data = (sel != CB_ERR)
                            ? SendMessageW(g_h_combo_process, CB_GETITEMDATA, sel, 0)
                            : -1;

                        // Synthetic item selection (-2): target didn't change (still armed for browsed target).
                        // If already waiting, don't restart watcher unnecessarily.
                        if (data != -2) {
                            // User picked a real process or All Processes: clear browsed target
                            // and synchronously remove any orphaned synthetic (-2) combo entry
                            clear_browsed_target();
                            int count = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0));
                            for (int i = count - 1; i >= 0; --i) {
                                if (SendMessageW(g_h_combo_process, CB_GETITEMDATA, i, 0) == -2) {
                                    SendMessageW(g_h_combo_process, CB_DELETESTRING, i, 0);
                                }
                            }
                            if (g_controller && !g_controller->is_capturing()) {
                                g_controller->enumerate_graphical_processes_async();
                            }
                        }

                        auto cfg = read_gui_config();
                        g_controller->update_target_filter(cfg.target_pid, cfg.target_process_name);
                    } else if (wmEvent == CBN_DROPDOWN) {
                        apply_combo_popup_border(g_h_combo_process, COLOR_TEXT_LABEL);
                        if (g_controller && !g_controller->is_capturing()) {
                            g_controller->enumerate_graphical_processes_async();
                        }
                    }
                    break;
                }

                case IDC_COMBO_SEVERITY_FILTER: {
                    if (wmEvent == CBN_SELCHANGE) {
                        int sel = static_cast<int>(SendMessageW(g_h_combo_sev_filter, CB_GETCURSEL, 0, 0));
                        if (sel == 0) g_settings_config.list_severity_filter = ReportSeverity::ALL;
                        else if (sel == 2) g_settings_config.list_severity_filter = ReportSeverity::DANGER;
                        else g_settings_config.list_severity_filter = ReportSeverity::WARNING;
                        refresh_stutter_listview();
                        update_severity_filter_tooltip();
                    } else if (wmEvent == CBN_DROPDOWN) {
                        apply_combo_popup_border(g_h_combo_sev_filter, COLOR_TEXT_LABEL);
                    }
                    break;
                }
            }
            return 0;
        }

        case WM_NOTIFY: {
            LPNMHDR pnm = reinterpret_cast<LPNMHDR>(lParam);
            if (pnm->code == TTN_GETDISPINFOW && g_h_sev_tooltip != nullptr && pnm->hwndFrom == g_h_sev_tooltip) {
                auto* pdi = reinterpret_cast<LPNMTTDISPINFOW>(lParam);
                const bool for_copy_ai = pnm->idFrom == reinterpret_cast<UINT_PTR>(g_h_btn_copy_ai);
                pdi->lpszText = const_cast<LPWSTR>(for_copy_ai ? tr("tip.copy_ai") : g_sev_tooltip_text.c_str());
                pdi->hinst = nullptr;
                return 0;
            }
            if (pnm->idFrom == IDC_LIST_STUTTERS) {
                if (pnm->code == LVN_ITEMCHANGED) {
                    LPNMLISTVIEW pnmlv = reinterpret_cast<LPNMLISTVIEW>(lParam);
                    if (pnmlv->uChanged & LVIF_STATE) {
                        int next_selected = g_selected_stutter_index;
                        if (pnmlv->uNewState & LVIS_SELECTED) {
                            int lv_item = pnmlv->iItem;
                            if (lv_item < 0) {
                                lv_item = ListView_GetNextItem(g_h_list_stutters, -1, LVNI_FOCUSED | LVNI_SELECTED);
                                if (lv_item < 0) {
                                    lv_item = ListView_GetNextItem(g_h_list_stutters, -1, LVNI_SELECTED);
                                }
                            }
                            next_selected = (lv_item >= 0) ? get_stutter_index_from_listview(lv_item) : -1;
                        } else if (pnmlv->uOldState & LVIS_SELECTED) {
                            if (ListView_GetSelectedCount(g_h_list_stutters) == 0) {
                                next_selected = -1;
                            } else {
                                int deselected_idx = (pnmlv->iItem >= 0) ? get_stutter_index_from_listview(pnmlv->iItem) : -1;
                                if (pnmlv->iItem < 0 || deselected_idx == g_selected_stutter_index) {
                                    int fallback_lv = ListView_GetNextItem(g_h_list_stutters, -1, LVNI_FOCUSED | LVNI_SELECTED);
                                    if (fallback_lv < 0) {
                                        fallback_lv = ListView_GetNextItem(g_h_list_stutters, -1, LVNI_SELECTED);
                                    }
                                    next_selected = (fallback_lv >= 0) ? get_stutter_index_from_listview(fallback_lv) : -1;
                                }
                            }
                        }

                        if (next_selected != g_selected_stutter_index) {
                            g_selected_stutter_index = next_selected;
                            update_inspector(g_selected_stutter_index);
                            invalidate_inspector_header(hwnd);
                        }
                    }
                } else if (pnm->code == LVN_KEYDOWN) {
                    LPNMLVKEYDOWN pnmkd = reinterpret_cast<LPNMLVKEYDOWN>(lParam);
                    if (pnmkd->wVKey == 'C' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                        copy_selected_report_json(hwnd);
                    }
                } else if (pnm->code == NM_CUSTOMDRAW) {
                    LPNMLVCUSTOMDRAW pCustomDraw = reinterpret_cast<LPNMLVCUSTOMDRAW>(lParam);
                    switch (pCustomDraw->nmcd.dwDrawStage) {
                        case CDDS_PREPAINT:
                            return CDRF_NOTIFYITEMDRAW;

                        case CDDS_ITEMPREPAINT:
                            // Attribution stripe removed — no POSTPAINT notification requested.
                            if (draw_selected_row(pCustomDraw->nmcd.hdc, static_cast<int>(pCustomDraw->nmcd.dwItemSpec))) {
                                return CDRF_SKIPDEFAULT;
                            }
                            return CDRF_NOTIFYSUBITEMDRAW;

                        case CDDS_SUBITEM | CDDS_ITEMPREPAINT: {
                            int item_idx = static_cast<int>(pCustomDraw->nmcd.dwItemSpec);
                            int sub_idx  = pCustomDraw->iSubItem;
                            bool is_selected = (ListView_GetItemState(g_h_list_stutters, item_idx, LVIS_SELECTED) & LVIS_SELECTED) != 0;

                            if (is_selected) {
                                pCustomDraw->clrTextBk = COLOR_LIST_SEL;
                                pCustomDraw->clrText = RGB(255, 255, 255);
                            } else {
                                pCustomDraw->clrTextBk = (item_idx % 2 == 0) ? COLOR_LIST_BG : COLOR_LIST_ROW_ALT;
                                pCustomDraw->clrText = COLOR_TEXT_BRIGHT;

                                int stutter_idx = get_stutter_index_from_listview(item_idx);
                                if (stutter_idx >= 0 && stutter_idx < static_cast<int>(g_stutters.size())) {
                                    const auto& rec = g_stutters[stutter_idx];
                                    if (sub_idx == 4) { // Duration is the only retained semantic accent
                                        pCustomDraw->clrText = get_severity_color(rec.severity);
                                    }
                                    // Confidence column (sub_idx == 6) intentionally neutral.
                                }
                            }
                            return CDRF_DODEFAULT;
                        }
                    }
                }
            }
            break;
        }

        case WM_TIMER: {
            if (wParam == reinterpret_cast<UINT_PTR>(g_h_btn_copy)) {
                KillTimer(hwnd, wParam);
                SetWindowTextW(g_h_btn_copy, tr("main.copy_record"));
                InvalidateRect(g_h_btn_copy, NULL, TRUE);
                return 0;
            } else if (wParam == reinterpret_cast<UINT_PTR>(g_h_btn_copy_card)) {
                KillTimer(hwnd, wParam);
                SetWindowTextW(g_h_btn_copy_card, tr("main.copy_image"));
                InvalidateRect(g_h_btn_copy_card, NULL, TRUE);
                return 0;
            } else if (wParam == reinterpret_cast<UINT_PTR>(g_h_btn_export)) {
                KillTimer(hwnd, wParam);
                SetWindowTextW(g_h_btn_export, tr("main.save_record"));
                InvalidateRect(g_h_btn_export, NULL, TRUE);
                return 0;
            } else if (wParam == reinterpret_cast<UINT_PTR>(g_h_btn_export_card)) {
                KillTimer(hwnd, wParam);
                SetWindowTextW(g_h_btn_export_card, tr("main.save_image"));
                InvalidateRect(g_h_btn_export_card, NULL, TRUE);
                return 0;
            } else if (wParam == reinterpret_cast<UINT_PTR>(g_h_btn_copy_ai)) {
                KillTimer(hwnd, wParam);
                SetWindowTextW(g_h_btn_copy_ai, tr("main.copy_ai"));
                InvalidateRect(g_h_btn_copy_ai, NULL, TRUE);
                return 0;
            }
            break;
        }

        case WM_DPICHANGED: {
            UINT new_dpi = LOWORD(wParam);
            const RECT* prcNewWindow = reinterpret_cast<const RECT*>(lParam);

            RECT work_area{};
            HMONITOR hMon = MonitorFromRect(prcNewWindow, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (hMon && GetMonitorInfoW(hMon, &mi)) {
                work_area = mi.rcWork;
            } else {
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0);
            }

            apply_effective_ui_scale(g_settings_config.ui_scale, new_dpi, work_area, MAIN_WINDOW_STYLE);
            update_fonts_for_dpi(new_dpi);
            g_osd_toast.hide();

            RECT rc_outer = { 0, 0, scale_px(MAIN_BASE_CLIENT_W, new_dpi), scale_px(MAIN_BASE_CLIENT_H, new_dpi) };
            DWORD dwStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
            DWORD dwExStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
            const SIZE fit = fit_window_size(rc_outer.right, rc_outer.bottom, dwStyle, dwExStyle, new_dpi, work_area);
            int win_w = fit.cx;
            int win_h = fit.cy;

            int pos_x = prcNewWindow->left;
            int pos_y = prcNewWindow->top;
            if (work_area.right > work_area.left && work_area.bottom > work_area.top) {
                if (pos_x + win_w > work_area.right)  pos_x = work_area.right - win_w;
                if (pos_y + win_h > work_area.bottom) pos_y = work_area.bottom - win_h;
                if (pos_x < work_area.left) pos_x = work_area.left;
                if (pos_y < work_area.top)  pos_y = work_area.top;
            }

            SetWindowPos(hwnd, NULL, pos_x, pos_y, win_w, win_h, SWP_NOZORDER | SWP_NOACTIVATE);
            layout_main_window(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }

        case WM_HOTKEY: {
            if (g_browse_dialog_open) {
                return 0; // Ignore hotkey while Browse file dialog is open
            }
            if (g_h_settings_dlg != nullptr && IsWindow(g_h_settings_dlg)) {
                return 0; // Ignore hotkey while modal settings dialog is active (intentionally kept active during live Benchmark view)
            }
            if (!close_save_notice()) {
                return 0; // 保存先のフォルダを選択している間は、記録を始めない
            }
            if (wParam == ID_HOTKEY_TOGGLE_CAPTURE && g_controller) {
                auto cur_state = g_controller->current_state();
                if (cur_state == GuiSessionState::IDLE) {
                    auto cfg = read_gui_config();
                    latch_armed_target(cfg);
                    g_controller->start_session_async(cfg);
                } else if (g_controller->is_capturing()) {
                    g_controller->stop_session_async();
                }
            }
            return 0;
        }

        case WM_STUTTO_SAVE_NOTICE: {
            const auto dir_changed = [] {
                if (g_selected_stutter_index < 0) update_inspector(-1);
            };
            show_start_notices(hwnd, dir_changed, [] {
                if (g_controller) g_controller->save_pc_info_now(read_gui_config());
            });
            return 0;
        }

        case WM_DISPLAYCHANGE: { // 日本語版で足した物: PC の情報の、モニターを調べ直す
            if (g_controller) g_controller->note_display_changed();
            break;
        }

        // Custom Stuttometer Notifications
        case WM_STUTTO_STATE_CHANGE: {
            const auto state = g_controller
                ? g_controller->current_state()
                : static_cast<GuiSessionState>(wParam);
            update_session_ui_state(state);
            return 0;
        }

        case WM_STUTTO_TRIGGER: {
            std::unique_ptr<TriggerGuiPayload> payload(reinterpret_cast<TriggerGuiPayload*>(lParam));
            if (payload) {
                auto report = std::make_unique<DiagnosticReport>(std::move(payload->report));
                if (g_settings_config.enable_osd &&
                    !stuttometer::should_suppress_event_context(report->event_context)) {
                    const double vblank_ref = (report->hardware_vblank_ms > 0.0)
                        ? report->hardware_vblank_ms
                        : report->present_threshold_ms;
                    const auto sev = stuttometer::classify_severity(report->trigger, vblank_ref);
                    if (stuttometer::meets_min_severity(sev, g_settings_config.min_osd_severity)) {
                        const uint64_t now_tick = GetTickCount64();
                        const uint64_t cooldown_ms = static_cast<uint64_t>(std::max(100.0, g_settings_config.cooldown_ms));
                        if (g_last_osd_toast_tick == 0 || (now_tick - g_last_osd_toast_tick) >= cooldown_ms) {
                            g_last_osd_toast_tick = now_tick;
                            g_osd_toast.show(*report, g_settings_config.osd_duration_ms, g_settings_config.osd_position);
                        }
                    }
                }
                handle_new_report(std::move(report), std::move(payload->raw_window));
            }
            return 0;
        }

        case WM_STUTTO_METRICS: {
            std::unique_ptr<GuiMetrics> metrics(reinterpret_cast<GuiMetrics*>(lParam));
            if (metrics) {
                if (metrics->total_events_recorded > 0) {
                    g_has_received_data = true;
                }

                update_metrics_text();
                update_clear_button_state();

                // Invalidate the telemetry badge region with inflation
                invalidate_telemetry_badge(hwnd);
            }
            return 0;
        }

        case WM_STUTTO_PROCESSES_UPDATED: {
            std::unique_ptr<ProcessList> procs(reinterpret_cast<ProcessList*>(lParam));
            handle_processes_updated(std::move(procs));
            return 0;
        }

        case WM_STUTTO_LOG: {
            std::unique_ptr<std::string> log_line(reinterpret_cast<std::string*>(lParam));
            if (log_line && !log_line->empty()) {
                g_has_received_data = true;
                append_engine_log(ui::decode_log(*log_line));
                if (g_selected_stutter_index < 0) {
                    update_inspector(-1);
                }
                update_clear_button_state();
            }
            return 0;
        }

        case WM_STUTTO_TARGET_ATTACHED: {
            g_is_target_waiting = false;
            g_target_attach_tick = GetTickCount64();
            reset_osd_aggregation_state();
            update_session_ui_state(g_controller ? g_controller->current_state() : g_current_session_state);
            update_metrics_text();

            invalidate_status_pill(hwnd);
            invalidate_telemetry_badge(hwnd);
            return 0;
        }

        case WM_STUTTO_TARGET_DETACHED: {
            // Latch active gameplay duration from attach tick if attached
            if (g_target_attach_tick > 0) {
                g_capture_elapsed_seconds = (GetTickCount64() - g_target_attach_tick) / 1000;
                g_target_attach_tick = 0;
            }
            // Zero g_capture_start_tick so subsequent STOPPING/IDLE transitions do not
            // overwrite active gameplay time with total session time (including pre-launch wait).
            g_capture_start_tick = 0;
            g_is_target_waiting = false;
            reset_osd_aggregation_state();
            g_osd_toast.hide();
            update_metrics_text();

            // Auto-finish the capture session on target exit
            if (g_controller && g_controller->is_capturing()) {
                g_controller->stop_session_async();
            }
            return 0;
        }

        // High-Contrast Control Coloring Handlers
        case WM_CTLCOLORSTATIC: {
            HDC hdcStatic = (HDC)wParam;
            HWND hCtl = (HWND)lParam;
            if (hCtl == g_h_edit_inspector) {
                SetBkColor(hdcStatic, COLOR_INPUT_BG);
                SetTextColor(hdcStatic, COLOR_TEXT_PRI);
                return (LRESULT)g_theme.br_input;
            }
            if (hCtl == g_h_lbl_target) {
                SetBkColor(hdcStatic, COLOR_HEADER_BG);
                SetTextColor(hdcStatic, COLOR_TEXT_LABEL);
                return (LRESULT)g_theme.br_header;
            }
            if (hCtl == g_h_lbl_sev_filter) {
                SetBkColor(hdcStatic, COLOR_BG);
                SetTextColor(hdcStatic, COLOR_TEXT_LABEL);
                return (LRESULT)g_theme.br_bg;
            }
            SetBkColor(hdcStatic, COLOR_BG);
            SetTextColor(hdcStatic, COLOR_TEXT_PRI);
            return (LRESULT)g_theme.br_bg;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = (HDC)wParam;
            HWND hCtl = (HWND)lParam;
            if (hCtl == g_h_edit_inspector) {
                SetBkColor(hdcEdit, COLOR_INPUT_BG);
                SetTextColor(hdcEdit, COLOR_TEXT_PRI);
                return (LRESULT)g_theme.br_input;
            }
            SetBkColor(hdcEdit, COLOR_INPUT_BG);
            SetTextColor(hdcEdit, COLOR_TEXT_PRI);
            return (LRESULT)g_theme.br_input;
        }

        case WM_CTLCOLORLISTBOX: {
            HDC hdcListBox = (HDC)wParam;
            SetBkColor(hdcListBox, COLOR_INPUT_BG);
            SetTextColor(hdcListBox, COLOR_TEXT_PRI);
            return (LRESULT)g_theme.br_input;
        }

        case WM_QUERYENDSESSION: {
            save_user_settings();
            return TRUE;
        }

        case WM_ENDSESSION: {
            if (wParam == TRUE) {
                if (g_controller) {
                    g_controller->shutdown();
                }
            }
            return 0;
        }

        case WM_CLOSE: {
            save_user_settings();
            ShowWindow(hwnd, SW_HIDE);
            DestroyWindow(hwnd);
            return 0;
        }

        case WM_DESTROY: {
            UnregisterHotKey(hwnd, ID_HOTKEY_TOGGLE_CAPTURE);

            g_osd_toast.destroy();
            stop_capture_sound();

            if (g_controller) {
                g_controller->shutdown();
            }

            MSG msg;
            while (PeekMessageW(&msg, hwnd, WM_STUTTO_STATE_CHANGE, WM_STUTTO_TARGET_DETACHED, PM_REMOVE)) {
                if (msg.message == WM_STUTTO_TRIGGER && msg.lParam) {
                    delete reinterpret_cast<TriggerGuiPayload*>(msg.lParam);
                } else if (msg.message == WM_STUTTO_METRICS && msg.lParam) {
                    delete reinterpret_cast<GuiMetrics*>(msg.lParam);
                } else if (msg.message == WM_STUTTO_PROCESSES_UPDATED && msg.lParam) {
                    delete reinterpret_cast<ProcessList*>(msg.lParam);
                } else if (msg.message == WM_STUTTO_LOG && msg.lParam) {
                    delete reinterpret_cast<std::string*>(msg.lParam);
                }
            }

            g_controller.reset();
            g_stutters.clear();
            {
                std::lock_guard<std::mutex> lock(g_engine_logs_mutex);
                g_engine_logs.clear();
            }

            PostQuitMessage(0);
            return 0;
        }

        case WM_NCDESTROY: {
            // Clear global window handles after all child windows are destroyed
            scroll_view_forget(hwnd);
            g_hwnd_main = nullptr;
            g_h_settings_dlg = nullptr;
            g_h_sev_tooltip = nullptr;
            g_h_lbl_target = nullptr;
            g_h_combo_process = nullptr;
            g_h_btn_browse_target = nullptr;
            g_h_lbl_sev_filter = nullptr;
            g_h_combo_sev_filter = nullptr;
            g_h_btn_start = nullptr;
            g_h_btn_stop = nullptr;
            g_h_btn_settings = nullptr;
            g_h_btn_session_summary = nullptr;
            g_h_btn_clear = nullptr;
            g_h_btn_copy_ai = nullptr;
            g_h_btn_export = nullptr;
            g_h_btn_copy = nullptr;
            g_h_btn_export_card = nullptr;
            g_h_btn_copy_card = nullptr;
            g_h_list_stutters = nullptr;
            g_h_edit_inspector = nullptr;
            g_h_list_header = nullptr;

            // Destroy cached GDI objects & fonts after all child windows are destroyed
            g_theme.destroy();
            destroy_theme_fonts();
            break;
        }
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

void relayout_main_window() {
    if (g_hwnd_main && IsWindow(g_hwnd_main)) {
        layout_main_window(g_hwnd_main);
    }
}

} // namespace stuttometer::gui

// メイン画面の種類の名前
static constexpr const wchar_t* MAIN_WINDOW_CLASS = L"StuttometerMainWindowClass";

// Win32 Application Entry Point
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*pCmdLine*/, int nCmdShow) {
    _wsetlocale(LC_ALL, L"C");  // Pin C locale before any wfmt/vswprintf_s call
    stuttometer::i18n::set_language(stuttometer::gui::g_language); // 設定を読み込む前の知らせも、日本語で表示する

    // 起動できるのは1つだけ。先に起動した物がある時は、その画面を手前に表示して終了する
    stuttometer::gui::init_settings_path();
    const stuttometer::gui::SingleInstance instance(stuttometer::gui::g_settings_file_path, MAIN_WINDOW_CLASS);
    if (instance.started_as() == stuttometer::gui::StartedAs::SECOND) return 0;
    if (instance.started_as() == stuttometer::gui::StartedAs::NO_REPLY) {
        stuttometer::gui::load_user_settings(); // 利用者が選択した言語で知らせる
        stuttometer::gui::apply_language_setting();
        MessageBoxW(NULL, stuttometer::tr("app.already_running"), stuttometer::tr("app.window_title"), MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        return 1;
    }

    HRESULT hr_com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!stuttometer::gui::CardRenderer::initialize()) {
        OutputDebugStringA("[Stuttometer] Warning: CardRenderer::initialize() failed. Visual cards disabled.\n");
    }

    INITCOMMONCONTROLSEX icex{};
    icex.dwSize = sizeof(icex);
    icex.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_BAR_CLASSES | ICC_HOTKEY_CLASS;
    InitCommonControlsEx(&icex);

    stuttometer::gui::init_process_dark_mode();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = stuttometer::gui::MainWindowProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL; // Handled in WM_PAINT to eliminate flicker
    wc.lpszClassName = MAIN_WINDOW_CLASS;

    HICON hIconBig = (HICON)LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    HICON hIconSmall = (HICON)LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!hIconBig) hIconBig = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    if (!hIconSmall) hIconSmall = hIconBig;

    wc.hIcon = hIconBig ? hIconBig : LoadIcon(NULL, IDI_APPLICATION);
    wc.hIconSm = hIconSmall ? hIconSmall : wc.hIcon;

    if (!RegisterClassExW(&wc)) {
        MessageBoxW(NULL, stuttometer::tr("app.error_class"), stuttometer::tr("app.error_title"), MB_OK | MB_ICONERROR);
        stuttometer::gui::stop_capture_sound();
    stuttometer::gui::CardRenderer::shutdown();
        if (SUCCEEDED(hr_com)) CoUninitialize();
        return 1;
    }

    // Load user settings before initial window sizing so persisted ui_scale applies on first paint
    stuttometer::gui::load_user_settings();
    stuttometer::gui::apply_language_setting();

    UINT init_dpi = GetDpiForSystem();
    if (init_dpi == 0) {
        init_dpi = 96;
        HDC screen = GetDC(NULL);
        if (screen) {
            init_dpi = GetDeviceCaps(screen, LOGPIXELSY);
            ReleaseDC(NULL, screen);
        }
    }

    // Query work area before sizing so ui_scale can be clamped to fit the screen
    const RECT work_area = stuttometer::gui::work_area_of(nullptr);
    stuttometer::gui::apply_effective_ui_scale(
        stuttometer::gui::g_settings_config.ui_scale,
        init_dpi,
        work_area,
        stuttometer::gui::MAIN_WINDOW_STYLE);

    int base_w = stuttometer::gui::scale_px(stuttometer::gui::MAIN_BASE_CLIENT_W, init_dpi);
    int base_h = stuttometer::gui::scale_px(stuttometer::gui::MAIN_BASE_CLIENT_H, init_dpi);

    // INTENTIONAL DESIGN DECISION:
    // Fixed window style (no WS_THICKFRAME / WS_MAXIMIZEBOX) guarantees a locked, clean dashboard window.
    DWORD dwStyle = stuttometer::gui::MAIN_WINDOW_STYLE;
    // 画面に収まらない時は、画面の大きさまで縮めて、縦と横のスクロールで表示する
    const SIZE fit = stuttometer::gui::fit_window_size(base_w, base_h, dwStyle, 0, init_dpi, work_area);
    int win_w = fit.cx;
    int win_h = fit.cy;

    // Center window on screen work area (accounting for Windows taskbar)
    int screen_w = work_area.right - work_area.left;
    int screen_h = work_area.bottom - work_area.top;
    int pos_x = work_area.left + (screen_w > win_w ? (screen_w - win_w) / 2 : 0);
    int pos_y = work_area.top + (screen_h > win_h ? (screen_h - win_h) / 2 : 0);

    HWND hwnd = CreateWindowExW(
        0,
        MAIN_WINDOW_CLASS,
        stuttometer::tr("app.window_title"),
        dwStyle,
        pos_x, pos_y,
        win_w, win_h,
        NULL, NULL, hInstance, NULL
    );

    if (!hwnd) {
        MessageBoxW(NULL, stuttometer::tr("app.error_window"), stuttometer::tr("app.error_title"), MB_OK | MB_ICONERROR);
        stuttometer::gui::stop_capture_sound();
    stuttometer::gui::CardRenderer::shutdown();
        if (SUCCEEDED(hr_com)) CoUninitialize();
        return 1;
    }

    if (hIconBig) SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig);
    if (hIconSmall) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall);
    stuttometer::gui::apply_window_dark_titlebar(hwnd);

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);
    if (stuttometer::gui::save_notice_wanted() || stuttometer::gui::pc_info_question_wanted()) {
        PostMessageW(hwnd, stuttometer::gui::WM_STUTTO_SAVE_NOTICE, 0, 0);
    }
    stuttometer::gui::watch_print_screen();

    MSG msg;
    HWND last_focus = nullptr;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        if (!hwnd || !IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (const HWND focus = GetFocus(); focus != last_focus) {
            last_focus = focus;
            stuttometer::gui::scroll_view_reveal(hwnd, focus);
        }
    }

    stuttometer::gui::unwatch_print_screen();
    if (hIconBig) DestroyIcon(hIconBig);
    if (hIconSmall && hIconSmall != hIconBig) DestroyIcon(hIconSmall);

    stuttometer::gui::stop_capture_sound();
    stuttometer::gui::CardRenderer::shutdown();
    if (SUCCEEDED(hr_com)) CoUninitialize();

    return static_cast<int>(msg.wParam);
}
