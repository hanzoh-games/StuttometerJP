#include "gui_state.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/internal/gui_constants.hpp"

#include <shlobj.h>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <nlohmann/json.hpp>

namespace stuttometer::gui {

// Global UI State Handles and Variables
HWND g_hwnd_main = nullptr;
HWND g_h_settings_dlg = nullptr;
std::unique_ptr<GuiController> g_controller;
std::deque<StutterRecord> g_stutters;
uint32_t g_next_stutter_id = 1;
int g_selected_stutter_index = -1;

HWND g_h_lbl_target = nullptr;
HWND g_h_combo_process = nullptr;
HWND g_h_btn_browse_target = nullptr;
HWND g_h_lbl_sev_filter = nullptr;
HWND g_h_combo_sev_filter = nullptr;

HWND g_h_btn_start = nullptr;
HWND g_h_btn_stop = nullptr;
HWND g_h_btn_settings = nullptr;
HWND g_h_btn_session_summary = nullptr;
HWND g_h_btn_clear = nullptr;
HWND g_h_btn_copy_ai = nullptr;
HWND g_h_btn_export = nullptr;
HWND g_h_btn_copy = nullptr;
HWND g_h_btn_export_card = nullptr;
HWND g_h_btn_copy_card = nullptr;
HWND g_h_list_stutters = nullptr;
HWND g_h_edit_inspector = nullptr;
HWND g_h_list_header = nullptr;

OsdToast g_osd_toast;

GuiConfig g_settings_config;
bool g_sound_cues_enabled = true;
bool g_advanced_unlocked = false;
uint32_t g_hotkey_vk = VK_F11;
uint32_t g_hotkey_mods = MOD_CONTROL;
std::wstring g_settings_file_path;
std::string g_settings_last_target_process;
std::string g_browsed_target_process_name;
ProcessList g_cached_processes;
std::string g_language = "ja";
bool g_hide_save_notice = false;

GuiSessionState g_current_session_state = GuiSessionState::IDLE;
uint64_t g_capture_start_tick = 0;
uint64_t g_capture_elapsed_seconds = 0;
bool g_is_target_waiting = false;
uint64_t g_target_attach_tick = 0;
std::string g_armed_target_name;
bool g_has_received_data = false;
uint32_t g_session_stutter_count = 0;
uint32_t g_session_audio_count = 0;
uint32_t g_session_network_count = 0;
bool g_session_counts_network = false;
std::wstring g_metrics_text;
bool g_degraded_banner_active = false;
std::wstring g_degraded_banner_text;

std::deque<std::wstring> g_engine_logs;
std::mutex g_engine_logs_mutex;

void append_engine_log(std::wstring log_msg) {
    std::lock_guard<std::mutex> lock(g_engine_logs_mutex);
    g_engine_logs.push_back(std::move(log_msg));
    if (g_engine_logs.size() > gui_constants::MAX_ENGINE_LOGS) {
        g_engine_logs.erase(g_engine_logs.begin());
    }
}

std::wstring utf8_to_wstring(std::string_view str) {
    return stuttometer::utf8_to_utf16(str);
}

std::string wstring_to_utf8(const std::wstring& wstr) {
    return stuttometer::utf16_to_utf8(wstr);
}

std::wstring format_hotkey_display(UINT fsModifiers, UINT vk) {
    std::wstring res;
    if (fsModifiers & MOD_CONTROL) res += L"Ctrl+";
    if (fsModifiers & MOD_SHIFT)   res += L"Shift+";
    if (fsModifiers & MOD_ALT)     res += L"Alt+";
    if (fsModifiers & MOD_WIN)     res += L"Win+";

    if (vk >= VK_F1 && vk <= VK_F24) {
        res += L"F" + std::to_wstring(vk - VK_F1 + 1);
    } else if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        res += static_cast<wchar_t>(vk);
    } else if (vk == VK_PAUSE) {
        res += L"Pause";
    } else if (vk == VK_SCROLL) {
        res += L"ScrollLock";
    } else if (vk == VK_INSERT) {
        res += L"Insert";
    } else if (vk == VK_DELETE) {
        res += L"Delete";
    } else if (vk == VK_HOME) {
        res += L"Home";
    } else if (vk == VK_END) {
        res += L"End";
    } else if (vk == VK_PRIOR) {
        res += L"PageUp";
    } else if (vk == VK_NEXT) {
        res += L"PageDown";
    } else {
        wchar_t key_name[64]{};
        UINT scan_code = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        if (GetKeyNameTextW(scan_code << 16, key_name, 64) > 0) {
            res += key_name;
        } else if (vk != 0) {
            res += trf("main.key_number", { { "number", vk } });
        } else {
            res += tr("main.key_none");
        }
    }
    return res;
}

std::wstring format_duration(uint64_t total_seconds) {
    uint64_t hrs = total_seconds / 3600;
    uint64_t mins = (total_seconds % 3600) / 60;
    uint64_t secs = total_seconds % 60;
    wchar_t buf[32];
    if (hrs > 0) {
        swprintf_s(buf, L"%02llu:%02llu:%02llu", hrs, mins, secs);
    } else {
        swprintf_s(buf, L"%02llu:%02llu", mins, secs);
    }
    return std::wstring(buf);
}

void init_settings_path() {
    wchar_t appdata_path[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, appdata_path))) {
        std::wstring dir = std::wstring(appdata_path) + L"\\Stuttometer";
        CreateDirectoryW(dir.c_str(), NULL);
        g_settings_file_path = dir + L"\\settings.json";
    }
}

namespace {

// Windows の決まったフォルダの場所。分からない時は空
std::wstring known_folder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw) path = raw;
    CoTaskMemFree(raw);
    return path;
}

std::wstring folder_in(std::wstring base, std::wstring_view name) {
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    if (base.empty()) return {};
    return base + L'\\' + std::wstring(name);
}

} // namespace

std::wstring resolve_app_reports_dir() {
    std::wstring base = known_folder(FOLDERID_LocalAppData);
    if (base.empty()) {
        wchar_t env_buf[MAX_PATH]{};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", env_buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) base.assign(env_buf, n);
    }
    return folder_in(std::move(base), L"Stuttometer\\Reports");
}

std::wstring resolve_default_reports_dir() {
    std::wstring dir = folder_in(known_folder(FOLDERID_Documents), L"Stuttometer");
    return dir.empty() ? resolve_app_reports_dir() : dir;
}

void use_default_save_dir(GuiConfig& config) {
    config.output_dir = resolve_default_reports_dir();
    config.auto_save_default_dir = !config.output_dir.empty();
}

int nearest_choice(std::span<const uint32_t> choices, uint32_t value) noexcept {
    const auto distance = [value](uint32_t choice) { return choice > value ? choice - value : value - choice; };
    const auto it = std::min_element(choices.begin(), choices.end(), [&](uint32_t a, uint32_t b) { return distance(a) < distance(b); });
    return static_cast<int>(it - choices.begin());
}

namespace {

// 選択肢の中の値だけを使う(設定ファイルの値を手で書き換えた時は、一番近い選択肢にする)
void read_choice(const nlohmann::json& j, const char* name, std::span<const uint32_t> choices, uint32_t& value) {
    const auto it = j.find(name);
    if (it == j.end() || !it->is_number()) return;
    const double number = (std::clamp)(it->get<double>(), 0.0, 1'000'000.0);
    value = choices[static_cast<size_t>(nearest_choice(choices, static_cast<uint32_t>(number)))];
}

} // namespace

void apply_edition_defaults(GuiConfig& config) {
    if (config.ui_scale == 1.0) config.ui_scale = 1.25;
    const bool not_saving = config.output_dir.empty();
    // 元の Stuttometer の初めの保存先のままの時も、日本語版の初めの保存先にする(利用者が選んだ場所は、そのまま使う)
    if (not_saving || config.output_dir == resolve_app_reports_dir()) use_default_save_dir(config);
    if (not_saving && !config.output_dir.empty()) config.auto_save_mode = AutoSaveMode::SESSION_BUNDLE;
}

void apply_language_setting() {
    if (!i18n::set_language(g_language) && g_language != "ja") {
        i18n::set_language("ja");
    }
    for (auto& message : i18n::take_messages()) {
        append_engine_log(std::move(message));
    }
}

void load_user_settings() {
    init_settings_path();
    bool saved_by_this_edition = false;
    try {
        std::ifstream f(g_settings_file_path);
        if (!g_settings_file_path.empty() && f.is_open()) {
            nlohmann::json j;
            f >> j;
            deserialize_gui_settings_from_json(
                j,
                g_settings_config,
                g_hotkey_vk,
                g_hotkey_mods,
                g_sound_cues_enabled,
                g_advanced_unlocked,
                g_settings_last_target_process,
                g_browsed_target_process_name
            );
            if (const auto it = j.find("language"); it != j.end() && it->is_string()) {
                g_language = it->get<std::string>();
                saved_by_this_edition = true;
            }
            const auto is_on = [&j](const char* name, bool when_missing = false) {
                const auto it = j.find(name);
                return it != j.end() && it->is_boolean() ? it->get<bool>() : when_missing;
            };
            if (is_on("auto_save_default_dir") && !g_settings_config.output_dir.empty()) use_default_save_dir(g_settings_config);
            g_hide_save_notice = is_on("hide_save_notice");
            read_choice(j, "auto_save_max_file_mb", AUTO_SAVE_FILE_MB_CHOICES, g_settings_config.auto_save_max_file_mb);
            read_choice(j, "auto_save_keep_files", AUTO_SAVE_KEEP_CHOICES, g_settings_config.auto_save_keep_files);
            read_choice(j, "auto_save_keep_reports", AUTO_SAVE_KEEP_CHOICES, g_settings_config.auto_save_keep_reports);
            if (const auto it = j.find("save_pc_info"); it != j.end() && it->is_boolean()) { // まだ聞いていない時は、この行が無い
                g_settings_config.pc_info_consent = it->get<bool>() ? PcInfoConsent::YES : PcInfoConsent::NO;
            }
            g_settings_config.enable_network = is_on("enable_network", true);
            read_choice(j, "network_delay_ms", NETWORK_DELAY_MS_CHOICES, g_settings_config.network_delay_ms);
        }
    } catch (...) {
        // Non-fatal, keep defaults
    }
    if (!saved_by_this_edition) apply_edition_defaults(g_settings_config);
}

std::string get_running_combo_target_name() {
    if (g_h_combo_process && IsWindow(g_h_combo_process)) {
        int cur_sel = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0));
        if (cur_sel > 0) {
            LRESULT data = SendMessageW(g_h_combo_process, CB_GETITEMDATA, cur_sel, 0);
            if (data >= 0 && data < static_cast<LRESULT>(g_cached_processes.size())) {
                return wstring_to_utf8(g_cached_processes[data].name);
            }
        }
    }
    return "";
}

void save_user_settings() {
    if (g_settings_file_path.empty()) return;
    try {
        std::string running_target = get_running_combo_target_name();
        nlohmann::json j = serialize_gui_settings_to_json(
            g_settings_config,
            g_hotkey_vk,
            g_hotkey_mods,
            g_sound_cues_enabled,
            g_advanced_unlocked,
            running_target,
            g_browsed_target_process_name
        );
        // 日本語版で足した設定は、保存する記録の中の設定の写しに入れないため、ここでだけ書く
        j["language"] = g_language;
        j["auto_save_default_dir"] = g_settings_config.auto_save_default_dir;
        j["hide_save_notice"] = g_hide_save_notice;
        j["auto_save_max_file_mb"] = g_settings_config.auto_save_max_file_mb;
        j["auto_save_keep_files"] = g_settings_config.auto_save_keep_files;
        j["auto_save_keep_reports"] = g_settings_config.auto_save_keep_reports;
        if (g_settings_config.pc_info_consent != PcInfoConsent::NOT_ASKED) {
            j["save_pc_info"] = g_settings_config.pc_info_consent == PcInfoConsent::YES;
        }
        j["enable_network"] = g_settings_config.enable_network;
        j["network_delay_ms"] = g_settings_config.network_delay_ms;

        std::ofstream f(g_settings_file_path);
        if (f.is_open()) {
            f << j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
        }
    } catch (...) {
        // Non-fatal
    }
}

void clear_browsed_target() {
    if (g_browsed_target_process_name.empty()) return;
    g_browsed_target_process_name.clear();
    save_user_settings();
}

void update_metrics_text() {
    uint64_t elapsed_secs = 0;
    uint32_t stutters = g_session_stutter_count;

    if (g_is_target_waiting) {
        // While waiting for target process to launch, hold time and stutter count at 0
        elapsed_secs = 0;
        stutters = 0;
    } else if (g_target_attach_tick > 0) {
        // Target attached: measure time from attachment
        elapsed_secs = (GetTickCount64() - g_target_attach_tick) / 1000;
    } else if (g_capture_start_tick != 0) {
        // System-wide (All Processes): measure time from capture start
        elapsed_secs = (GetTickCount64() - g_capture_start_tick) / 1000;
    } else {
        elapsed_secs = g_capture_elapsed_seconds;
    }

    const std::wstring time = format_duration(elapsed_secs);
    if (g_settings_config.enable_audio) {
        g_metrics_text = trf("metrics.line_audio", { { "time", time }, { "count", stutters }, { "audio", g_session_audio_count } });
    } else {
        g_metrics_text = trf("metrics.line", { { "time", time }, { "count", stutters } });
    }
    if (g_session_counts_network) {
        g_metrics_text += L"  |  " + trf("metrics.network", { { "count", g_is_target_waiting ? 0u : g_session_network_count } });
    }
}

GuiConfig read_gui_config() {
    GuiConfig cfg = g_settings_config;

    auto is_pid_alive = [](uint32_t pid) noexcept -> bool {
        if (pid == 0) return false;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hProc) return false;
        DWORD exit_code = 0;
        const bool alive = GetExitCodeProcess(hProc, &exit_code) && exit_code == STILL_ACTIVE;
        CloseHandle(hProc);
        return alive;
    };

    // Browsed target takes precedence when set (CBN_SELCHANGE clears it on
    // any deliberate non-synthetic combo selection). Prefer this over combo
    // itemData to remain race-free while an async combo refresh is in flight.
    if (!g_browsed_target_process_name.empty()) {
        for (const auto& p : g_cached_processes) {
            if (matches_process_name(wstring_to_utf8(p.name), g_browsed_target_process_name)) {
                cfg.target_pid = is_pid_alive(p.pid) ? p.pid : 0;
                cfg.target_process_name = wstring_to_utf8(p.name);
                return cfg;
            }
        }
        // Target not currently running - armed waiting mode.
        cfg.target_pid = 0;
        cfg.target_process_name = g_browsed_target_process_name;
        return cfg;
    }

    // No browsed target - use combo selection.
    if (g_h_combo_process && IsWindow(g_h_combo_process)) {
        int cur_sel = static_cast<int>(SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0));
        if (cur_sel > 0) {
            LRESULT data = SendMessageW(g_h_combo_process, CB_GETITEMDATA, cur_sel, 0);
            if (data >= 0 && data < static_cast<LRESULT>(g_cached_processes.size())) {
                const uint32_t cached_pid = g_cached_processes[data].pid;
                cfg.target_pid = is_pid_alive(cached_pid) ? cached_pid : 0;
                cfg.target_process_name = wstring_to_utf8(g_cached_processes[data].name);
            }
        } else if (cur_sel == 0) {
            // "All Processes (System-Wide)"
            cfg.target_pid = 0;
            cfg.target_process_name.clear();
        }
    }
    // Fallthrough (C-3): no combo, no browsed target. cfg retains g_settings_config
    // defaults, which today never include a stale target_process_name.

    return cfg;
}

void apply_fonts_to_main_controls() {
    if (g_h_lbl_target) SendMessageW(g_h_lbl_target, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_lbl_sev_filter) SendMessageW(g_h_lbl_sev_filter, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_combo_process) {
        SendMessageW(g_h_combo_process, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        SendMessageW(g_h_combo_process, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_dpi(20));
        SendMessageW(g_h_combo_process, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_dpi(22));
    }
    if (g_h_btn_browse_target) SendMessageW(g_h_btn_browse_target, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_combo_sev_filter) {
        SendMessageW(g_h_combo_sev_filter, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        SendMessageW(g_h_combo_sev_filter, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_dpi(20));
        SendMessageW(g_h_combo_sev_filter, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_dpi(22));
    }
    if (g_h_btn_settings) SendMessageW(g_h_btn_settings, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_session_summary) SendMessageW(g_h_btn_session_summary, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_start) SendMessageW(g_h_btn_start, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_stop) SendMessageW(g_h_btn_stop, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_clear) SendMessageW(g_h_btn_clear, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_copy_ai) SendMessageW(g_h_btn_copy_ai, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_export) SendMessageW(g_h_btn_export, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_copy) SendMessageW(g_h_btn_copy, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_export_card) SendMessageW(g_h_btn_export_card, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_btn_copy_card) SendMessageW(g_h_btn_copy_card, WM_SETFONT, (WPARAM)g_font_ui_bold, TRUE);
    if (g_h_list_stutters) SendMessageW(g_h_list_stutters, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    if (g_h_edit_inspector) {
        SendMessageW(g_h_edit_inspector, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        apply_inspector_margins(); // 字を付け直すと、余白が Windows の初めの幅に戻るため
    }
}

void apply_inspector_margins() {
    if (!g_h_edit_inspector) return;
    SendMessageW(g_h_edit_inspector, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(scale_dpi(INSPECTOR_MARGIN_LEFT), scale_dpi(INSPECTOR_MARGIN_RIGHT)));
}

} // namespace stuttometer::gui
