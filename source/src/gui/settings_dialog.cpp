#include "settings_dialog.hpp"
#include "theme.hpp"
#include "gui_state.hpp"
#include "dark_controls.hpp"
#include "gui_helpers.hpp"
#include "save_notice.hpp"
#include "scroll_view.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/ui_text.hpp"

#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <string>
#include <vector>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace stuttometer::gui {

// 設定の画面の、中身の大きさ(倍率 100% の時)
constexpr int SETTINGS_LEFT_EXTRA = 52; // 左の列を、右の列よりどれだけ広くするか(「保持するファイル数」の行が収まる幅)
constexpr int SETTINGS_BASE_W = 960 + SETTINGS_LEFT_EXTRA;
constexpr int SETTINGS_BASE_H = 620;

// Settings Dialog Control IDs
constexpr int IDC_SET_HOTKEY_EDIT    = 2001;
constexpr int IDC_SET_CHK_SOUND      = 2002;
constexpr int IDC_SET_CHK_AUDIO      = 2004;
constexpr int IDC_SET_COMBO_TIER     = 2005;
constexpr int IDC_SET_EDIT_PRE_WIN   = 2006;
constexpr int IDC_SET_EDIT_POST_WIN  = 2007;
constexpr int IDC_SET_EDIT_COOLDOWN  = 2008;
constexpr int IDC_SET_COMBO_BUFFER   = 2009;
constexpr int IDC_SET_EDIT_DPC       = 2010;
constexpr int IDC_SET_EDIT_ISR       = 2011;
constexpr int IDC_SET_EDIT_DISK      = 2012;
constexpr int IDC_SET_EDIT_CSWITCH   = 2013;
constexpr int IDC_SET_EDIT_SMI       = 2014;
constexpr int IDC_SET_BTN_RESET      = 2015;
constexpr int IDC_SET_BTN_SAVE       = 2017;
constexpr int IDC_SET_CHK_ADVANCED   = 2018;
constexpr int IDC_SET_EDIT_MEM_ALLOC = 2019;
constexpr int IDC_SET_EDIT_MEM_TRIM  = 2020;
constexpr int IDC_SET_EDIT_MEM_PHYS  = 2021;
constexpr int IDC_SET_COMBO_TRIG_MODE = 2022;
constexpr int IDC_SET_EDIT_SPIKE_MULT = 2023;
constexpr int IDC_SET_EDIT_MIN_DELTA  = 2024;
constexpr int IDC_SET_CHK_JUDDER      = 2025;
constexpr int IDC_SET_EDIT_TARGET_FPS = 2026;
constexpr int IDC_SET_CHK_AUTO_SAVE        = 2027;
constexpr int IDC_SET_EDIT_AUTO_SAVE       = 2028;
constexpr int IDC_SET_BTN_BROWSE_AUTO_SAVE = 2029;
constexpr int IDC_SET_EDIT_D3D12_PSO       = 2030;
constexpr int IDC_SET_EDIT_VRAM_DEMOTED    = 2031;
constexpr int IDC_SET_CHK_OSD              = 2032;
constexpr int IDC_SET_COMBO_OSD_POS        = 2033;
constexpr int IDC_SET_BTN_CANCEL           = 2034;
constexpr int IDC_SET_COMBO_PACING_PROFILE = 2035;
constexpr int IDC_SET_LBL_PROFILE_HINT     = 2036;
constexpr int IDC_SET_COMBO_PRESET         = 2037;
constexpr int IDC_SET_EDIT_JUDDER_MIN_ALT  = 2038;
constexpr int IDC_SET_COMBO_AUTO_SAVE_MODE = 2039;
constexpr int IDC_SET_CHK_TRANSITION_SALIENCE = 2040;
constexpr int IDC_SET_COMBO_UI_SCALE          = 2041;
constexpr int IDC_SET_COMBO_LANGUAGE          = 2042;
constexpr int IDC_SET_COMBO_MAX_FILE          = 2043;
constexpr int IDC_SET_COMBO_KEEP              = 2044;
constexpr int IDC_SET_CHK_NETWORK             = 2045;
constexpr int IDC_SET_COMBO_NETWORK_DELAY     = 2046;
constexpr int IDC_SET_CHK_PC_INFO             = 2047;



// -----------------------------------------------------------------------------
// Settings Dialog Implementation
// -----------------------------------------------------------------------------
// Settings Dialog State & Event Handling
// -----------------------------------------------------------------------------
struct ScopedNotificationSuppressor {
    bool& flag;
    explicit ScopedNotificationSuppressor(bool& f) noexcept : flag(f) { flag = true; }
    ~ScopedNotificationSuppressor() noexcept { flag = false; }
    ScopedNotificationSuppressor(const ScopedNotificationSuppressor&) = delete;
    ScopedNotificationSuppressor& operator=(const ScopedNotificationSuppressor&) = delete;
    ScopedNotificationSuppressor(ScopedNotificationSuppressor&&) = delete;
    ScopedNotificationSuppressor& operator=(ScopedNotificationSuppressor&&) = delete;
};

struct SettingsDialogFonts {
    HFONT ui{nullptr};
    HFONT ui_bold{nullptr};
    HFONT ui_sm_bold{nullptr};
};

static SettingsDialogFonts create_settings_dialog_fonts(UINT dpi) noexcept {
    if (dpi == 0) dpi = 96;
    const i18n::LanguageInfo& lang = i18n::current_language();
    const int scale_ui    = scale_px(lang.font_px, dpi);
    const int scale_ui_sm = scale_px(lang.small_font_px, dpi);
    SettingsDialogFonts f;
    f.ui         = CreateFontW(scale_ui, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, lang.font.c_str());
    f.ui_bold    = CreateFontW(scale_ui, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, lang.font.c_str());
    f.ui_sm_bold = CreateFontW(scale_ui_sm, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, lang.font.c_str());
    return f;
}

static void destroy_settings_dialog_fonts(SettingsDialogFonts& f) noexcept {
    if (f.ui) { DeleteObject(f.ui); f.ui = nullptr; }
    if (f.ui_bold) { DeleteObject(f.ui_bold); f.ui_bold = nullptr; }
    if (f.ui_sm_bold) { DeleteObject(f.ui_sm_bold); f.ui_sm_bold = nullptr; }
}

struct SettingsDialogState {
    UINT dpi{96};
    HFONT font_ui{nullptr};
    HFONT font_ui_bold{nullptr};
    HFONT font_ui_sm_bold{nullptr};

    uint32_t hotkey_vk{VK_F11};
    uint32_t hotkey_mods{MOD_CONTROL};
    uint32_t original_hotkey_vk{VK_F11};
    uint32_t original_hotkey_mods{MOD_CONTROL};
    bool advanced_unlocked{false};

    HWND h_content{nullptr}; // 4つの枠を入れる所(縦と横にスクロールする)

    HWND h_hotkey_edit{nullptr};
    HWND h_combo_ui_scale{nullptr};
    HWND h_combo_language{nullptr};
    std::vector<std::string> language_ids; // 「言語」の選択肢と同じ順番の記号
    HWND h_chk_sound{nullptr};
    HWND h_chk_audio{nullptr};
    HWND h_chk_network{nullptr};         // 通信の遅延も検出する
    HWND h_combo_network_delay{nullptr}; // 通常より何ミリ秒以上遅い時に記録するか
    HWND h_chk_auto_save{nullptr};
    HWND h_combo_auto_save_mode{nullptr};
    HWND h_edit_auto_save{nullptr};
    HWND h_btn_browse_auto_save{nullptr};
    HWND h_combo_max_file{nullptr}; // 1ファイルの最大サイズ
    HWND h_combo_keep{nullptr};     // 保持するファイル数(「単位」と最大サイズを変更すると、選択肢の文も変わる)
    HWND h_chk_pc_info{nullptr};    // PC とゲームの設定の情報も保存する
    HWND h_chk_osd{nullptr};
    HWND h_combo_osd_pos{nullptr};
    HWND h_chk_advanced{nullptr};
    HWND h_combo_tier{nullptr};
    HWND h_edit_pre_win{nullptr};
    HWND h_edit_post_win{nullptr};
    HWND h_edit_cooldown{nullptr};
    HWND h_combo_buffer{nullptr};
    HWND h_edit_dpc{nullptr};
    HWND h_edit_isr{nullptr};
    HWND h_edit_disk{nullptr};
    HWND h_edit_cswitch{nullptr};
    HWND h_edit_smi{nullptr};
    HWND h_edit_mem_alloc{nullptr};
    HWND h_edit_mem_trim{nullptr};
    HWND h_edit_mem_phys{nullptr};
    HWND h_edit_d3d12_pso{nullptr};
    HWND h_edit_vram_demoted{nullptr};
    HWND h_combo_preset{nullptr};
    HWND h_combo_trig_mode{nullptr};
    HWND h_combo_pacing_profile{nullptr};
    HWND h_edit_target_fps{nullptr};
    HWND h_edit_spike_mult{nullptr};
    HWND h_edit_min_delta{nullptr};
    HWND h_lbl_profile_hint{nullptr};
    HWND h_chk_judder{nullptr};
    HWND h_edit_judder_min_alt{nullptr};
    HWND h_chk_transition_salience{nullptr};
    HWND h_btn_reset{nullptr};
    HWND h_btn_cancel{nullptr};
    HWND h_btn_save{nullptr};
    HWND h_tooltip{nullptr};

    DetectionPreset current_preset{DetectionPreset::BALANCED};
    PacingProfile current_profile{PacingProfile::AUTO_ADAPTIVE};
    PacingProfile previous_preset{PacingProfile::AUTO_ADAPTIVE};
    double custom_spike_mult{2.0};
    double custom_min_delta{4.0};
    uint8_t custom_judder_min_alt{5};
    ReportSeverity min_report_severity{ReportSeverity::WARNING};
    double judder_swing_ratio{0.50};
    uint8_t dwm_min_missed_vblanks{2};
    uint8_t kernel_frame_stall_min_missed_vblanks{2};
    uint32_t osd_duration_ms{3500};
    uint32_t keep_files{20};    // 保持するファイル数(記録1回ごとの時)
    uint32_t keep_reports{100}; // 保持するファイル数(カクつき1件ごとの時)
    uint32_t target_pid{0};
    DisplayRefreshInfo detected_display{};
    bool smi_threshold_manual{false};
    bool smi_edited_by_user{false};
    bool defaults_reset{false};
    // Set to true around any programmatic edit-control update (e.g. SetWindowTextW) to prevent spurious manual-flag commitment
    bool suppress_change_notification{false};

    // Synchronized Hit-Testing Rectangles for Master Banner & Checkbox Labels
    RECT rc_lbl_scale{};
    RECT rc_lbl_lang{};
    RECT rc_lbl_adv{};
    RECT rc_lbl_snd{};
    RECT rc_lbl_aud{};
    RECT rc_lbl_network{};
    RECT rc_lbl_auto_save{};
    RECT rc_lbl_pc_info{};
    RECT rc_lbl_osd{};
    RECT rc_lbl_judder{};
    RECT rc_lbl_transition_salience{};
};

// 「自動」と入力されているか。空の時と、英語の「Auto」も、自動として扱う。
static bool is_auto_text(const std::wstring& text) {
    return text.empty() || _wcsicmp(text.c_str(), L"Auto") == 0 || _wcsicmp(text.c_str(), tr("settings.auto")) == 0;
}

static LRESULT CALLBACK SettingsHotkeySubclassProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* state = reinterpret_cast<SettingsDialogState*>(dwRefData);
    switch (uMsg) {
        case WM_NCDESTROY:
            RemovePropW(hwnd, L"OnCard");
            RemovePropW(hwnd, L"OnHeader");
            RemoveWindowSubclass(hwnd, SettingsHotkeySubclassProc, uIdSubclass);
            break;

        case WM_SETFONT:
        case WM_SIZE: {
            LRESULT res = DefSubclassProc(hwnd, uMsg, wParam, lParam);
            HFONT hFont = (uMsg == WM_SETFONT) ? reinterpret_cast<HFONT>(wParam) : nullptr;
            apply_edit_centered_padding(hwnd, hFont);
            return res;
        }

        case WM_NCHITTEST:
            return HTCLIENT;

        case WM_SETCURSOR: {
            SetCursor(LoadCursor(NULL, IDC_ARROW));
            return TRUE;
        }

        case WM_SETFOCUS: {
            LRESULT res = DefSubclassProc(hwnd, uMsg, wParam, lParam);
            if (state) {
                state->original_hotkey_vk = state->hotkey_vk;
                state->original_hotkey_mods = state->hotkey_mods;
            }
            SetWindowTextW(hwnd, tr("settings.hotkey_prompt"));
            apply_edit_centered_padding(hwnd);
            SendMessageW(hwnd, EM_SETSEL, static_cast<WPARAM>(-1), 0);
            HideCaret(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
            return res;
        }

        case WM_KILLFOCUS: {
            LRESULT res = DefSubclassProc(hwnd, uMsg, wParam, lParam);
            if (state) {
                std::wstring hk_str = format_hotkey_display(state->hotkey_mods, state->hotkey_vk);
                SetWindowTextW(hwnd, hk_str.c_str());
                apply_edit_centered_padding(hwnd);
            }
            SendMessageW(hwnd, EM_SETSEL, static_cast<WPARAM>(-1), 0);
            HideCaret(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
            return res;
        }

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: {
            SetFocus(hwnd);
            HideCaret(hwnd);
            return 0;
        }

        case WM_NCCALCSIZE: {
            if (wParam) {
                return calc_edit_nc_size(hwnd, wParam, lParam);
            }
            break;
        }

        case WM_NCPAINT: {
            paint_edit_nc_frame(hwnd);
            return 0;
        }

        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, g_theme.br_input);
            return 1;
        }

        case WM_PAINT: {
            LRESULT res = DefSubclassProc(hwnd, uMsg, wParam, lParam);
            HideCaret(hwnd);
            paint_edit_border(hwnd);
            return res;
        }

        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS;

        case WM_CHAR:
        case WM_UNICHAR:
        case WM_SYSCHAR:
            return 0; // Block raw typing

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (wParam == VK_ESCAPE) {
                if (state) {
                    state->hotkey_vk = state->original_hotkey_vk;
                    state->hotkey_mods = state->original_hotkey_mods;
                    std::wstring hk_str = format_hotkey_display(state->hotkey_mods, state->hotkey_vk);
                    SetWindowTextW(hwnd, hk_str.c_str());
                    apply_edit_centered_padding(hwnd);
                }
                SetFocus(GetParent(hwnd));
                return 0;
            }

            if (wParam == VK_CONTROL || wParam == VK_LCONTROL || wParam == VK_RCONTROL) {
                SetWindowTextW(hwnd, trf("settings.hotkey_holding", { { "key", L"Ctrl" } }).c_str());
                apply_edit_centered_padding(hwnd);
                return 0;
            }
            if (wParam == VK_MENU || wParam == VK_LMENU || wParam == VK_RMENU) {
                SetWindowTextW(hwnd, trf("settings.hotkey_holding", { { "key", L"Alt" } }).c_str());
                apply_edit_centered_padding(hwnd);
                return 0;
            }
            if (wParam == VK_SHIFT || wParam == VK_LSHIFT || wParam == VK_RSHIFT) {
                SetWindowTextW(hwnd, trf("settings.hotkey_holding", { { "key", L"Shift" } }).c_str());
                apply_edit_centered_padding(hwnd);
                return 0;
            }

            // Note: Ctrl and Alt (along with standalone function/navigation keys) are the only
            // modifier hotkeys supported by design to ensure reliable global registration and prevent
            // conflicts with Windows shell shortcuts or accidental game interruption.
            UINT vk = static_cast<UINT>(wParam);
            bool ctrl_down  = ((GetKeyState(VK_CONTROL) & 0x8000) != 0) || ((GetKeyState(VK_LCONTROL) & 0x8000) != 0) || ((GetKeyState(VK_RCONTROL) & 0x8000) != 0);
            bool alt_down   = ((GetKeyState(VK_MENU) & 0x8000) != 0) || ((GetKeyState(VK_LMENU) & 0x8000) != 0) || ((GetKeyState(VK_RMENU) & 0x8000) != 0) || ((lParam & (1 << 29)) != 0);
            bool shift_down = ((GetKeyState(VK_SHIFT) & 0x8000) != 0) || ((GetKeyState(VK_LSHIFT) & 0x8000) != 0) || ((GetKeyState(VK_RSHIFT) & 0x8000) != 0);

            bool is_f_key = (vk >= VK_F1 && vk <= VK_F24) || vk == VK_PAUSE || vk == VK_SCROLL || vk == VK_INSERT;

            if ((vk == VK_F1 || vk == VK_F5 || vk == VK_F10) && !ctrl_down && !alt_down && !shift_down) {
                SetWindowTextW(hwnd, tr("settings.hotkey_need"));
                apply_edit_centered_padding(hwnd);
                return 0;
            }

            if (!ctrl_down && !alt_down && !is_f_key) {
                SetWindowTextW(hwnd, tr("settings.hotkey_need"));
                apply_edit_centered_padding(hwnd);
                return 0;
            }

            UINT fsModifiers = MOD_NOREPEAT;
            if (ctrl_down)  fsModifiers |= MOD_CONTROL;
            if (shift_down) fsModifiers |= MOD_SHIFT;
            if (alt_down)   fsModifiers |= MOD_ALT;

            if (state) {
                state->hotkey_vk = vk;
                state->hotkey_mods = fsModifiers;
                std::wstring hk_str = format_hotkey_display(state->hotkey_mods, state->hotkey_vk);
                SetWindowTextW(hwnd, hk_str.c_str());
                apply_edit_centered_padding(hwnd);
            }

            SetFocus(GetParent(hwnd));
            return 0;
        }
    }
    return DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

static bool saves_whole_session(const SettingsDialogState* state) {
    return SendMessageW(state->h_combo_auto_save_mode, CB_GETCURSEL, 0, 0) == 1;
}

static uint32_t selected_max_file_mb(const SettingsDialogState* state) {
    const LRESULT sel = SendMessageW(state->h_combo_max_file, CB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= static_cast<LRESULT>(AUTO_SAVE_FILE_MB_CHOICES.size())) return GuiConfig{}.auto_save_max_file_mb;
    return AUTO_SAVE_FILE_MB_CHOICES[static_cast<size_t>(sel)];
}

// 「500 MB」「1.25 GB」の形にする
static std::wstring size_text(uint64_t megabytes) {
    if (megabytes < 1000) return trf("settings.size_mb", { { "count", megabytes } });
    const int decimals = (megabytes % 1000 == 0) ? 0 : (megabytes % 100 == 0) ? 1 : 2;
    return trf("settings.size_gb", { { "count", static_cast<double>(megabytes) / 1000.0, decimals } });
}

// 「保持するファイル数」の選択肢を作り直す。記録1回ごとの時は、使う容量の合計も表示する。
static void refill_keep_choices(SettingsDialogState* state) {
    const bool session = saves_whole_session(state);
    const uint64_t max_file_mb = selected_max_file_mb(state);
    SendMessageW(state->h_combo_keep, WM_SETREDRAW, FALSE, 0);
    SendMessageW(state->h_combo_keep, CB_RESETCONTENT, 0, 0);
    for (const uint32_t count : AUTO_SAVE_KEEP_CHOICES) {
        const std::wstring text = session
            ? trf("settings.keep_files_item", { { "count", count }, { "size", size_text(max_file_mb * count) } })
            : trf("settings.keep_reports_item", { { "count", count } });
        SendMessageW(state->h_combo_keep, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    const int sel = nearest_choice(AUTO_SAVE_KEEP_CHOICES, session ? state->keep_files : state->keep_reports);
    SendMessageW(state->h_combo_keep, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
    SendMessageW(state->h_combo_keep, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(state->h_combo_keep, nullptr, TRUE);
}

static void update_settings_dependencies(SettingsDialogState* state) {
    if (!state) return;
    bool auto_save_enabled = (SendMessageW(state->h_chk_auto_save, BM_GETCHECK, 0, 0) == BST_CHECKED);
    EnableWindow(state->h_combo_auto_save_mode, auto_save_enabled ? TRUE : FALSE);
    // ファイル1個の最大サイズは、記録1回を1つのファイルに書き足していく時だけ使う
    EnableWindow(state->h_combo_max_file, (auto_save_enabled && saves_whole_session(state)) ? TRUE : FALSE);
    EnableWindow(state->h_combo_keep, auto_save_enabled ? TRUE : FALSE);
    EnableWindow(state->h_edit_auto_save, auto_save_enabled ? TRUE : FALSE);
    EnableWindow(state->h_btn_browse_auto_save, auto_save_enabled ? TRUE : FALSE);
    EnableWindow(state->h_chk_pc_info, auto_save_enabled ? TRUE : FALSE);
    EnableWindow(state->h_combo_network_delay, SendMessageW(state->h_chk_network, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (state->h_content) {
        InvalidateRect(state->h_content, nullptr, FALSE);
    }

    bool osd_enabled = (SendMessageW(state->h_chk_osd, BM_GETCHECK, 0, 0) == BST_CHECKED);
    EnableWindow(state->h_combo_osd_pos, osd_enabled ? TRUE : FALSE);

    HWND SettingsDialogState::* const advanced_controls[] = {
        &SettingsDialogState::h_combo_tier,
        &SettingsDialogState::h_edit_pre_win,
        &SettingsDialogState::h_edit_post_win,
        &SettingsDialogState::h_edit_cooldown,
        &SettingsDialogState::h_combo_buffer,
        &SettingsDialogState::h_edit_dpc,
        &SettingsDialogState::h_edit_isr,
        &SettingsDialogState::h_edit_disk,
        &SettingsDialogState::h_edit_cswitch,
        &SettingsDialogState::h_edit_smi,
        &SettingsDialogState::h_edit_mem_alloc,
        &SettingsDialogState::h_edit_mem_trim,
        &SettingsDialogState::h_edit_mem_phys,
        &SettingsDialogState::h_edit_d3d12_pso,
        &SettingsDialogState::h_edit_vram_demoted,
        &SettingsDialogState::h_combo_trig_mode,
        &SettingsDialogState::h_edit_target_fps,
        &SettingsDialogState::h_chk_judder,
    };
    const BOOL enable_adv = state->advanced_unlocked ? TRUE : FALSE;
    for (auto m : advanced_controls) {
        HWND h = state->*m;
        if (h) {
            EnableWindow(h, enable_adv);
            InvalidateRect(h, NULL, TRUE);
        }
    }

    int tm_sel = static_cast<int>(SendMessageW(state->h_combo_trig_mode, CB_GETCURSEL, 0, 0));
    FrameTriggerMode mode = (tm_sel == 1) ? FrameTriggerMode::DYNAMIC_ONLY : ((tm_sel == 2) ? FrameTriggerMode::STATIC_ONLY : FrameTriggerMode::HYBRID);

    bool enable_profile = (mode != FrameTriggerMode::STATIC_ONLY);
    EnableWindow(state->h_combo_pacing_profile, enable_profile);

    bool enable_spike_edits = (state->advanced_unlocked && state->current_profile == PacingProfile::CUSTOM && mode != FrameTriggerMode::STATIC_ONLY);
    EnableWindow(state->h_edit_spike_mult, enable_spike_edits);
    EnableWindow(state->h_edit_min_delta, enable_spike_edits);

    bool enable_judder_alt = (state->advanced_unlocked && state->current_preset == DetectionPreset::CUSTOM && (SendMessageW(state->h_chk_judder, BM_GETCHECK, 0, 0) == BST_CHECKED));
    EnableWindow(state->h_edit_judder_min_alt, enable_judder_alt);

    if (mode == FrameTriggerMode::STATIC_ONLY) {
        SetWindowTextW(state->h_lbl_profile_hint, tr("settings.hint_static"));
    } else if (state->current_profile == PacingProfile::CUSTOM) {
        if (!state->advanced_unlocked) {
            SetWindowTextW(state->h_lbl_profile_hint, tr("settings.hint_custom"));
        } else {
            SetWindowTextW(state->h_lbl_profile_hint, L"");
        }
    } else {
        if (state->advanced_unlocked) {
            SetWindowTextW(state->h_lbl_profile_hint, tr("settings.hint_locked"));
        } else {
            SetWindowTextW(state->h_lbl_profile_hint, L"");
        }
    }

    InvalidateRect(state->h_combo_pacing_profile, NULL, TRUE);
    InvalidateRect(state->h_edit_spike_mult, NULL, TRUE);
    InvalidateRect(state->h_edit_min_delta, NULL, TRUE);
    InvalidateRect(state->h_edit_judder_min_alt, NULL, TRUE);
    InvalidateRect(state->h_lbl_profile_hint, NULL, TRUE);
}

static void toggle_advanced_settings(HWND hwnd, SettingsDialogState* state) {
    if (!state) return;
    if (!state->advanced_unlocked) {
        int res = show_centered_message_box(hwnd,
            tr("settings.unlock_text"),
            tr("settings.unlock_title"),
            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (!IsWindow(hwnd)) return;
        state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!state) return;
        if (res == IDYES) {
            state->advanced_unlocked = true;
            SendMessageW(state->h_chk_advanced, BM_SETCHECK, BST_CHECKED, 0);
        } else {
            state->advanced_unlocked = false;
            SendMessageW(state->h_chk_advanced, BM_SETCHECK, BST_UNCHECKED, 0);
        }
    } else {
        state->advanced_unlocked = false;
        SendMessageW(state->h_chk_advanced, BM_SETCHECK, BST_UNCHECKED, 0);
    }
    update_settings_dependencies(state);
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

struct SettingsLayout {
    UINT dpi{96};
    int width{0};
    int height{0};
    double v_scale{1.0};
    int margin{0};
    int gap{0};
    int left_w{0}, right_w{0};
    int ctrl_h{0};

    int c1_x{0}, c1_y{0}, c1_w{0}, c1_h{0};
    int c2_x{0}, c2_y{0}, c2_w{0}, c2_h{0};
    int c3_x{0}, c3_y{0}, c3_w{0}, c3_h{0};
    int c4_x{0}, c4_y{0}, c4_w{0}, c4_h{0};

    int r1_y{0}, r2_y{0}, r4_y{0}, r5_y{0}, r6_y{0}, r6b_y{0}, r6c_y{0}, r7_osd_y{0};
    int r10_y{0}, r11_y{0}, r12_y{0}, r13_y{0}, r14_y{0};
    int p0_y{0}, p1_y{0}, p2_y{0}, p3_y{0}, p4_y{0}, p5_hint_y{0}, p6_jud_y{0}, p7_sal_y{0};
    int sm_edit_x{0}, md_edit_x{0}, j_edit_x{0}, th_pacing_w{0};
    int k1_y{0}, k2_y{0}, k3_y{0}, k4_y{0}, k5_y{0};
    int col1_edit_x{0}, col2_edit_x{0}, th_edit_w{0};
    int f_y{0}, f_h{0};
    int content_h{0};
    int viewport_h{0};

    [[nodiscard]] int scale_y(int y) const {
        return static_cast<int>(scale_px(y, dpi) * v_scale + 0.5);
    }
};

static SettingsLayout compute_settings_layout(HWND hwnd, UINT dpi, int content_w = 0) {
    RECT client_rc{};
    GetClientRect(hwnd, &client_rc);

    SettingsLayout L;
    L.dpi = (dpi > 0) ? dpi : 96;
    L.width = client_rc.right;
    L.height = client_rc.bottom;

    const int target_h = scale_px(SETTINGS_BASE_H, L.dpi);
    if (L.height < target_h) {
        L.v_scale = (std::max)(0.85, static_cast<double>(L.height) / static_cast<double>(target_h));
    }

    L.margin = scale_px(16, L.dpi);
    L.gap = scale_px(14, L.dpi);
    const int inner_w = (content_w > 0) ? content_w : L.width;
    const int left_extra = scale_px(SETTINGS_LEFT_EXTRA, L.dpi);
    L.right_w = (inner_w - L.margin * 2 - L.gap - left_extra) / 2;
    L.left_w = L.right_w + left_extra;
    L.ctrl_h = (std::max)(scale_px(18, L.dpi), L.scale_y(24));

    const int c_left_x = L.margin;
    const int c_right_x = c_left_x + L.left_w + L.gap;

    // Card 1: General Preferences (Left Top)
    L.c1_x = c_left_x;
    L.c1_y = L.scale_y(16);
    L.c1_w = L.left_w;
    L.c1_h = L.scale_y(264);
    L.r1_y = L.c1_y + L.scale_y(30);
    L.r2_y = L.c1_y + L.scale_y(58);
    L.r4_y = L.c1_y + L.scale_y(86);
    L.r5_y = L.c1_y + L.scale_y(114);
    L.r6_y = L.c1_y + L.scale_y(142);
    L.r6b_y = L.c1_y + L.scale_y(170);
    L.r6c_y = L.c1_y + L.scale_y(198);
    L.r7_osd_y = L.c1_y + L.scale_y(226);

    // Card 3: Advanced Engine & Buffer Tuning (Right Top)
    L.c3_x = c_right_x;
    L.c3_y = L.scale_y(16);
    L.c3_w = L.right_w;
    L.c3_h = L.scale_y(264);
    L.r10_y = L.c3_y + L.scale_y(30);
    L.r11_y = L.c3_y + L.scale_y(64);
    L.r12_y = L.c3_y + L.scale_y(128);
    L.r13_y = L.c3_y + L.scale_y(160);
    L.r14_y = L.c3_y + L.scale_y(192);

    // Card 2: Frame Pacing & Judder Triggers (Left Bottom)
    L.c2_x = c_left_x;
    L.c2_y = L.scale_y(294);
    L.c2_w = L.left_w;
    L.c2_h = L.scale_y(260);
    L.p0_y = L.c2_y + L.scale_y(30);
    L.p1_y = L.c2_y + L.scale_y(58);
    L.p2_y = L.c2_y + L.scale_y(86);
    L.p3_y = L.c2_y + L.scale_y(114);
    L.p4_y = L.c2_y + L.scale_y(142);
    L.p5_hint_y = L.c2_y + L.scale_y(170);
    L.p6_jud_y = L.c2_y + L.scale_y(194);
    L.p7_sal_y = L.c2_y + L.scale_y(222);
    L.sm_edit_x = L.c2_x + scale_px(134, L.dpi);
    L.md_edit_x = L.c2_x + scale_px(354, L.dpi);
    L.j_edit_x = L.c2_x + scale_px(354, L.dpi);
    L.th_pacing_w = scale_px(48, L.dpi);

    // Card 4: Kernel & System Anomaly Thresholds (Right Bottom)
    L.c4_x = c_right_x;
    L.c4_y = L.scale_y(294);
    L.c4_w = L.right_w;
    L.c4_h = L.scale_y(260);
    L.k1_y = L.c4_y + L.scale_y(58);
    L.k2_y = L.c4_y + L.scale_y(90);
    L.k3_y = L.c4_y + L.scale_y(122);
    L.k4_y = L.c4_y + L.scale_y(154);
    L.k5_y = L.c4_y + L.scale_y(186);
    L.col1_edit_x = L.c4_x + scale_px(134, L.dpi);
    L.col2_edit_x = L.c4_x + scale_px(354, L.dpi);
    L.th_edit_w = scale_px(48, L.dpi);

    // Footer (pinned to bottom of outer dialog client area)
    L.f_h = (std::max)(scale_px(28, L.dpi), L.scale_y(34));
    const int footer_pad = (std::max)(scale_px(8, L.dpi), L.scale_y(16));
    L.f_y = (std::max)(0, L.height - L.f_h - footer_pad);
    L.viewport_h = (std::max)(scale_px(60, L.dpi), L.f_y - (std::max)(scale_px(4, L.dpi), L.scale_y(6)));
    L.content_h = L.c2_y + L.c2_h + L.scale_y(4);

    return L;
}

static void layout_settings_controls(HWND hwnd, SettingsDialogState* state) {
    if (!state) return;
    const UINT dpi = state->dpi;

    SettingsLayout L = compute_settings_layout(hwnd, dpi);
    if (state->h_content) {
        MoveWindow(state->h_content, 0, 0, L.width, L.viewport_h, FALSE);
        scroll_view_set_content(state->h_content, scale_px(SETTINGS_BASE_W, dpi), L.content_h);
        L = compute_settings_layout(hwnd, dpi, scroll_view_state(state->h_content).width);
    }
    const HWND content = state->h_content ? state->h_content : hwnd;

    HDC hdc = GetDC(hwnd);
    HFONT f_bold = state->font_ui_bold ? state->font_ui_bold : g_font_ui_bold;
    HFONT old_font = (HFONT)SelectObject(hdc, f_bold);

    const auto text_width = [hdc](const char* key) {
        const wchar_t* text = tr(key);
        SIZE sz{};
        GetTextExtentPoint32W(hdc, text, static_cast<int>(wcslen(text)), &sz);
        return static_cast<int>(sz.cx);
    };
    const int w_snd = text_width("settings.sound");
    const int w_aud = text_width("settings.audio");
    const int w_net = text_width("settings.network");
    const int w_pc  = text_width("settings.pc_info");
    const int w_adv = text_width("settings.unlock");
    const int w_jud = text_width("settings.judder");
    const int w_sal = text_width("settings.transition");
    const int w_scale = text_width("settings.scale");
    const int w_lang  = text_width("settings.language");

    SelectObject(hdc, old_font);
    ReleaseDC(hwnd, hdc);

    // ==========================================
    // LEFT COLUMN: Card 1 (General Preferences)
    // ==========================================
    // 右側の選択の欄(サイズ・言語・保持するファイル数・位置)は、左の端をそろえる。
    const int side_combo_x = L.c1_x + scale_px(314, dpi);
    const int side_combo_w = L.c1_x + L.c1_w - scale_px(14, dpi) - side_combo_x;
    // 「サイズ:」と「言語:」は、同じ位置から書き始める。長い言葉の時だけ、右の欄に重ならないように左へ広げる。
    const int side_right = side_combo_x - scale_px(4, dpi);
    const auto side_left = [&](int label_w) {
        return (std::min)(L.c1_x + scale_px(258, dpi), side_right - label_w - scale_px(2, dpi));
    };
    state->rc_lbl_scale = { side_left(w_scale), L.r1_y, side_right, L.r1_y + L.ctrl_h };
    state->rc_lbl_lang  = { side_left(w_lang), L.r2_y, side_right, L.r2_y + L.ctrl_h };

    place_child(content, state->h_hotkey_edit, L.c1_x + scale_px(140, dpi), L.r1_y, scale_px(110, dpi), L.ctrl_h);
    apply_edit_centered_padding(state->h_hotkey_edit);
    place_child(content, state->h_combo_ui_scale, side_combo_x, L.r1_y + scale_px(1, dpi), side_combo_w, scale_px(150, dpi));

    place_child(content, state->h_chk_sound, L.c1_x + scale_px(14, dpi), L.r2_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_snd = { L.c1_x + scale_px(32, dpi), L.r2_y, (std::min<int>)(L.c1_x + scale_px(32, dpi) + w_snd + scale_px(6, dpi), state->rc_lbl_lang.left - scale_px(4, dpi)), L.r2_y + L.ctrl_h };
    place_child(content, state->h_combo_language, side_combo_x, L.r2_y + scale_px(1, dpi), side_combo_w, scale_px(200, dpi));

    place_child(content, state->h_chk_audio, L.c1_x + scale_px(14, dpi), L.r4_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_aud = { L.c1_x + scale_px(32, dpi), L.r4_y, (std::min<int>)(L.c1_x + scale_px(32, dpi) + w_aud + scale_px(6, dpi), L.c1_x + L.c1_w - scale_px(14, dpi)), L.r4_y + L.ctrl_h };

    // 通信の遅延: 右側の選択の欄の左に、チェックマークの欄と文を並べる。長い言葉の時は、選択の欄の左の端を右へずらす。
    const int card_right = L.c1_x + L.c1_w - scale_px(14, dpi);
    const int net_label_w = w_net + scale_px(6, dpi);
    const int net_chk_x = (std::max)(static_cast<int>(state->rc_lbl_aud.right) + scale_px(4, dpi), side_right - net_label_w - scale_px(18, dpi));
    place_child(content, state->h_chk_network, net_chk_x, L.r4_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_network = { net_chk_x + scale_px(18, dpi), L.r4_y, (std::min)(net_chk_x + scale_px(18, dpi) + net_label_w, card_right - scale_px(60, dpi)), L.r4_y + L.ctrl_h };
    const int net_combo_x = (std::max)(side_combo_x, static_cast<int>(state->rc_lbl_network.right) + scale_px(4, dpi));
    place_child(content, state->h_combo_network_delay, net_combo_x, L.r4_y + scale_px(1, dpi), card_right - net_combo_x, scale_px(200, dpi));

    place_child(content, state->h_chk_auto_save, L.c1_x + scale_px(14, dpi), L.r5_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_auto_save = { L.c1_x + scale_px(32, dpi), L.r5_y, L.c1_x + scale_px(190, dpi), L.r5_y + L.ctrl_h };
    place_child(content, state->h_combo_auto_save_mode, L.c1_x + scale_px(252, dpi), L.r5_y + scale_px(1, dpi), L.c1_w - scale_px(266, dpi), scale_px(150, dpi));

    int browse_w = scale_px(66, dpi);
    int edit_as_x = L.c1_x + scale_px(140, dpi);
    int edit_as_w = (L.c1_x + L.c1_w - scale_px(14, dpi) - browse_w - scale_px(8, dpi)) - edit_as_x;
    place_child(content, state->h_edit_auto_save, edit_as_x, L.r6_y, edit_as_w, L.ctrl_h);
    RECT rc_as = { scale_px(4, dpi), scale_px(3, dpi), edit_as_w - scale_px(4, dpi), L.ctrl_h };
    SendMessageW(state->h_edit_auto_save, EM_SETRECTNP, 0, (LPARAM)&rc_as);
    SendMessageW(state->h_edit_auto_save, EM_SETCUEBANNER, (WPARAM)FALSE, (LPARAM)tr("settings.save_dir_default"));
    place_child(content, state->h_btn_browse_auto_save, edit_as_x + edit_as_w + scale_px(8, dpi), L.r6_y, browse_w, L.ctrl_h);

    place_child(content, state->h_combo_max_file, edit_as_x, L.r6b_y + scale_px(1, dpi), scale_px(74, dpi), scale_px(200, dpi));
    place_child(content, state->h_combo_keep, side_combo_x, L.r6b_y + scale_px(1, dpi), side_combo_w, scale_px(200, dpi));

    place_child(content, state->h_chk_pc_info, L.c1_x + scale_px(32, dpi), L.r6c_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_pc_info = { L.c1_x + scale_px(50, dpi), L.r6c_y, (std::min)(L.c1_x + scale_px(50, dpi) + w_pc + scale_px(6, dpi), card_right), L.r6c_y + L.ctrl_h };

    place_child(content, state->h_chk_osd, L.c1_x + scale_px(14, dpi), L.r7_osd_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_osd = { L.c1_x + scale_px(32, dpi), L.r7_osd_y, L.c1_x + scale_px(216, dpi), L.r7_osd_y + L.ctrl_h };
    place_child(content, state->h_combo_osd_pos, side_combo_x, L.r7_osd_y + scale_px(1, dpi), side_combo_w, scale_px(150, dpi));

    // ==========================================
    // RIGHT COLUMN: Card 3 (Advanced Engine & Buffer Tuning)
    // ==========================================
    place_child(content, state->h_combo_tier, L.c3_x + scale_px(140, dpi), L.r10_y + scale_px(1, dpi), L.c3_w - scale_px(154, dpi), scale_px(200, dpi));
    place_child(content, state->h_combo_buffer, L.c3_x + scale_px(140, dpi), L.r11_y + scale_px(1, dpi), L.c3_w - scale_px(154, dpi), scale_px(200, dpi));
    place_child(content, state->h_edit_pre_win, L.c3_x + scale_px(140, dpi), L.r12_y + scale_px(1, dpi), scale_px(48, dpi), L.ctrl_h);
    place_child(content, state->h_edit_post_win, L.c3_x + scale_px(140, dpi), L.r13_y + scale_px(1, dpi), scale_px(48, dpi), L.ctrl_h);
    place_child(content, state->h_edit_cooldown, L.c3_x + scale_px(140, dpi), L.r14_y + scale_px(1, dpi), scale_px(48, dpi), L.ctrl_h);

    // ==========================================
    // LEFT COLUMN: Card 2 (Frame Pacing & Judder Triggers)
    // ==========================================
    place_child(content, state->h_combo_preset, L.c2_x + scale_px(134, dpi), L.p0_y + scale_px(1, dpi), L.c2_w - scale_px(148, dpi), scale_px(150, dpi));
    place_child(content, state->h_combo_trig_mode, L.c2_x + scale_px(134, dpi), L.p1_y + scale_px(1, dpi), L.c2_w - scale_px(148, dpi), scale_px(150, dpi));
    place_child(content, state->h_combo_pacing_profile, L.c2_x + scale_px(134, dpi), L.p2_y + scale_px(1, dpi), L.c2_w - scale_px(148, dpi), scale_px(150, dpi));
    place_child(content, state->h_edit_target_fps, L.c2_x + scale_px(134, dpi), L.p3_y + scale_px(1, dpi), scale_px(48, dpi), L.ctrl_h);
    place_child(content, state->h_edit_spike_mult, L.sm_edit_x, L.p4_y + scale_px(1, dpi), L.th_pacing_w, L.ctrl_h);
    place_child(content, state->h_edit_min_delta, L.md_edit_x, L.p4_y + scale_px(1, dpi), L.th_pacing_w, L.ctrl_h);
    place_child(content, state->h_lbl_profile_hint, L.c2_x + scale_px(14, dpi), L.p5_hint_y, L.c2_w - scale_px(28, dpi), L.scale_y(18));

    place_child(content, state->h_chk_judder, L.c2_x + scale_px(14, dpi), L.p6_jud_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_judder = { L.c2_x + scale_px(32, dpi), L.p6_jud_y, (std::min<int>)(L.c2_x + scale_px(32, dpi) + w_jud + scale_px(6, dpi), L.c2_x + scale_px(230, dpi)), L.p6_jud_y + L.ctrl_h };
    place_child(content, state->h_edit_judder_min_alt, L.j_edit_x, L.p6_jud_y + scale_px(1, dpi), L.th_pacing_w, L.ctrl_h);

    place_child(content, state->h_chk_transition_salience, L.c2_x + scale_px(14, dpi), L.p7_sal_y + (L.ctrl_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi));
    state->rc_lbl_transition_salience = { L.c2_x + scale_px(32, dpi), L.p7_sal_y, (std::min<int>)(L.c2_x + scale_px(32, dpi) + w_sal + scale_px(6, dpi), L.c2_x + L.c2_w - scale_px(14, dpi)), L.p7_sal_y + L.ctrl_h };

    // ==========================================
    // RIGHT COLUMN: Card 4 (Kernel & System Anomaly Thresholds)
    // ==========================================
    // Left Sub-Column (CPU & GPU Pipeline)
    place_child(content, state->h_edit_dpc, L.col1_edit_x, L.k1_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_isr, L.col1_edit_x, L.k2_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_cswitch, L.col1_edit_x, L.k3_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_smi, L.col1_edit_x, L.k4_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_d3d12_pso, L.col1_edit_x, L.k5_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);

    // Right Sub-Column (Memory & Storage)
    place_child(content, state->h_edit_disk, L.col2_edit_x, L.k1_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_mem_alloc, L.col2_edit_x, L.k2_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_mem_trim, L.col2_edit_x, L.k3_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_mem_phys, L.col2_edit_x, L.k4_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);
    place_child(content, state->h_edit_vram_demoted, L.col2_edit_x, L.k5_y + scale_px(1, dpi), L.th_edit_w, L.ctrl_h);

    // ==========================================
    // FOOTER
    // ==========================================
    MoveWindow(state->h_btn_reset, L.margin, L.f_y, scale_px(130, dpi), L.f_h, TRUE);

    int chk_adv_x = L.margin + scale_px(130, dpi) + scale_px(20, dpi);
    MoveWindow(state->h_chk_advanced, chk_adv_x, L.f_y + (L.f_h - scale_px(18, dpi)) / 2, scale_px(18, dpi), scale_px(18, dpi), TRUE);
    state->rc_lbl_adv = { chk_adv_x + scale_px(20, dpi), L.f_y, chk_adv_x + scale_px(20, dpi) + w_adv + scale_px(8, dpi), L.f_y + L.f_h };

    int save_w = scale_px(125, dpi);
    int cancel_w = scale_px(100, dpi);
    int btn_gap = scale_px(10, dpi);
    int save_x = L.width - L.margin - save_w;
    int cancel_x = save_x - btn_gap - cancel_w;
    MoveWindow(state->h_btn_cancel, cancel_x, L.f_y, cancel_w, L.f_h, TRUE);
    MoveWindow(state->h_btn_save, save_x, L.f_y, save_w, L.f_h, TRUE);
}

static constexpr int profile_to_combo_index(PacingProfile p) noexcept {
    switch (p) {
        case PacingProfile::HIGH_REFRESH:  return 1;
        case PacingProfile::CONSERVATIVE:  return 2;
        case PacingProfile::CUSTOM:        return 3;
        case PacingProfile::AUTO_ADAPTIVE:
        default:                           return 0;
    }
}

static constexpr PacingProfile combo_index_to_profile(int idx) noexcept {
    switch (idx) {
        case 1:  return PacingProfile::HIGH_REFRESH;
        case 2:  return PacingProfile::CONSERVATIVE;
        case 3:  return PacingProfile::CUSTOM;
        default: return PacingProfile::AUTO_ADAPTIVE;
    }
}

static _locale_t get_cached_c_locale() noexcept {
    struct CachedCLocale {
        _locale_t loc{nullptr};
        CachedCLocale() noexcept : loc(_create_locale(LC_ALL, "C")) {}
        ~CachedCLocale() { if (loc) _free_locale(loc); }
    };
    static CachedCLocale s_c_locale;
    return s_c_locale.loc;
}

static void apply_profile_edit_texts(SettingsDialogState* state, PacingProfile profile) {
    if (!state) return;
    wchar_t sm_buf[32]{}, md_buf[32]{};
    if (profile == PacingProfile::AUTO_ADAPTIVE) {
        SetWindowTextW(state->h_edit_spike_mult, tr("settings.auto"));
        SetWindowTextW(state->h_edit_min_delta, tr("settings.auto"));
    } else if (profile == PacingProfile::HIGH_REFRESH) {
        swprintf_s(sm_buf, L"%.1f", HIGH_REFRESH_SPIKE_MULTIPLIER);
        swprintf_s(md_buf, L"%.1f", HIGH_REFRESH_MIN_DELTA_MS);
        SetWindowTextW(state->h_edit_spike_mult, sm_buf);
        SetWindowTextW(state->h_edit_min_delta, md_buf);
    } else if (profile == PacingProfile::CONSERVATIVE) {
        swprintf_s(sm_buf, L"%.1f", CONSERVATIVE_SPIKE_MULTIPLIER);
        swprintf_s(md_buf, L"%.1f", CONSERVATIVE_MIN_DELTA_MS);
        SetWindowTextW(state->h_edit_spike_mult, sm_buf);
        SetWindowTextW(state->h_edit_min_delta, md_buf);
    } else {
        swprintf_s(sm_buf, L"%.1f", state->custom_spike_mult);
        swprintf_s(md_buf, L"%.1f", state->custom_min_delta);
        SetWindowTextW(state->h_edit_spike_mult, sm_buf);
        SetWindowTextW(state->h_edit_min_delta, md_buf);
    }
}

static bool s_settings_saved = false;

static void paint_settings_cards(HDC mem_dc, const SettingsLayout& L, SettingsDialogState* state) {
    if (!state) return;
    const UINT dpi = state->dpi;
    HFONT f_ui = state->font_ui ? state->font_ui : g_font_ui;
    HFONT f_ui_bold = state->font_ui_bold ? state->font_ui_bold : g_font_ui_bold;
    HFONT f_ui_sm_bold = state->font_ui_sm_bold ? state->font_ui_sm_bold : g_font_ui_sm_bold;

    SelectObject(mem_dc, g_theme.br_card);
    SelectObject(mem_dc, g_theme.pen_card_border);
    RoundRect(mem_dc, L.c1_x, L.c1_y, L.c1_x + L.c1_w, L.c1_y + L.c1_h, scale_px(6, dpi), scale_px(6, dpi));
    RoundRect(mem_dc, L.c3_x, L.c3_y, L.c3_x + L.c3_w, L.c3_y + L.c3_h, scale_px(6, dpi), scale_px(6, dpi));
    RoundRect(mem_dc, L.c2_x, L.c2_y, L.c2_x + L.c2_w, L.c2_y + L.c2_h, scale_px(6, dpi), scale_px(6, dpi));
    RoundRect(mem_dc, L.c4_x, L.c4_y, L.c4_x + L.c4_w, L.c4_y + L.c4_h, scale_px(6, dpi), scale_px(6, dpi));

    // Section Headers (Title Case)
    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, COLOR_TEXT_PRI);

    RECT t1 = { L.c1_x + scale_px(14, dpi), L.c1_y + L.scale_y(6), L.c1_x + L.c1_w, L.c1_y + L.scale_y(24) };
    DrawTextW(mem_dc, tr("settings.general"), -1, &t1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT t3 = { L.c3_x + scale_px(14, dpi), L.c3_y + L.scale_y(6), L.c3_x + L.c3_w, L.c3_y + L.scale_y(24) };
    DrawTextW(mem_dc, tr("settings.engine"), -1, &t3, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT t2 = { L.c2_x + scale_px(14, dpi), L.c2_y + L.scale_y(6), L.c2_x + L.c2_w, L.c2_y + L.scale_y(24) };
    DrawTextW(mem_dc, tr("settings.pacing"), -1, &t2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT t4 = { L.c4_x + scale_px(14, dpi), L.c4_y + L.scale_y(6), L.c4_x + L.c4_w, L.c4_y + L.scale_y(24) };
    DrawTextW(mem_dc, tr("settings.thresholds"), -1, &t4, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Card 1 Labels (General Preferences)
    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, COLOR_TEXT_LABEL);

    RECT rc_lbl_hk = { L.c1_x + scale_px(14, dpi), L.r1_y, L.c1_x + scale_px(135, dpi), L.r1_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.hotkey"), -1, &rc_lbl_hk, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.scale"), -1, &state->rc_lbl_scale, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.language"), -1, &state->rc_lbl_lang, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.sound"), -1, &state->rc_lbl_snd, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.audio"), -1, &state->rc_lbl_aud, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.network"), -1, &state->rc_lbl_network, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.auto_save"), -1, &state->rc_lbl_auto_save, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    const bool auto_save_enabled = (SendMessageW(state->h_chk_auto_save, BM_GETCHECK, 0, 0) == BST_CHECKED);
    SetTextColor(mem_dc, auto_save_enabled ? COLOR_TEXT_LABEL : COLOR_TEXT_MUTED);
    RECT rc_lbl_as_mode = { L.c1_x + scale_px(196, dpi), L.r5_y, L.c1_x + scale_px(248, dpi), L.r5_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.save_unit"), -1, &rc_lbl_as_mode, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    RECT rc_lbl_as_dir = { L.c1_x + scale_px(32, dpi), L.r6_y, L.c1_x + scale_px(135, dpi), L.r6_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.save_dir"), -1, &rc_lbl_as_dir, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    RECT rc_lbl_keep = { L.c1_x + scale_px(220, dpi), L.r6b_y, L.c1_x + scale_px(311, dpi), L.r6b_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.keep"), -1, &rc_lbl_keep, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(mem_dc, tr("settings.pc_info"), -1, &state->rc_lbl_pc_info, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(mem_dc, (auto_save_enabled && saves_whole_session(state)) ? COLOR_TEXT_LABEL : COLOR_TEXT_MUTED);
    RECT rc_lbl_max_file = { L.c1_x + scale_px(32, dpi), L.r6b_y, L.c1_x + scale_px(138, dpi), L.r6b_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.max_file"), -1, &rc_lbl_max_file, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(mem_dc, COLOR_TEXT_LABEL);
    DrawTextW(mem_dc, tr("settings.toast"), -1, &state->rc_lbl_osd, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_pos = { L.c1_x + scale_px(220, dpi), L.r7_osd_y, L.c1_x + scale_px(276, dpi), L.r7_osd_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.position"), -1, &rc_lbl_pos, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    // Card 3 Labels (Advanced Engine & Buffer Tuning)
    COLORREF adv_lbl_color = state->advanced_unlocked ? COLOR_TEXT_LABEL : COLOR_TEXT_MUTED;
    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, adv_lbl_color);

    RECT rc_lbl_tier = { L.c3_x + scale_px(14, dpi), L.r10_y, L.c3_x + scale_px(136, dpi), L.r10_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.tier"), -1, &rc_lbl_tier, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_buf = { L.c3_x + scale_px(14, dpi), L.r11_y, L.c3_x + scale_px(136, dpi), L.r11_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.buffer"), -1, &rc_lbl_buf, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui_sm_bold);
    SetTextColor(mem_dc, COLOR_TEXT_MUTED);
    RECT rc_sub_win = { L.c3_x + scale_px(14, dpi), L.c3_y + L.scale_y(100), L.c3_x + L.c3_w, L.c3_y + L.scale_y(116) };
    DrawTextW(mem_dc, tr("settings.windows"), -1, &rc_sub_win, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, adv_lbl_color);

    RECT rc_lbl_pre = { L.c3_x + scale_px(14, dpi), L.r12_y, L.c3_x + scale_px(136, dpi), L.r12_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.window_pre"), -1, &rc_lbl_pre, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_post = { L.c3_x + scale_px(14, dpi), L.r13_y, L.c3_x + scale_px(136, dpi), L.r13_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.window_post"), -1, &rc_lbl_post, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_cd = { L.c3_x + scale_px(14, dpi), L.r14_y, L.c3_x + scale_px(136, dpi), L.r14_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.cooldown"), -1, &rc_lbl_cd, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui);
    SetTextColor(mem_dc, COLOR_TEXT_MUTED);
    RECT rc_lbl_pre_unit = { L.c3_x + scale_px(204, dpi), L.r12_y, L.c3_x + L.c3_w - scale_px(14, dpi), L.r12_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.range_pre"), -1, &rc_lbl_pre_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_post_unit = { L.c3_x + scale_px(204, dpi), L.r13_y, L.c3_x + L.c3_w - scale_px(14, dpi), L.r13_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.range_post"), -1, &rc_lbl_post_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_cd_unit = { L.c3_x + scale_px(204, dpi), L.r14_y, L.c3_x + L.c3_w - scale_px(14, dpi), L.r14_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.range_cooldown"), -1, &rc_lbl_cd_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    // Card 2 Labels (Frame Pacing & Judder Triggers)
    SelectObject(mem_dc, f_ui_bold);

    RECT rc_lbl_preset = { L.c2_x + scale_px(14, dpi), L.p0_y, L.c2_x + scale_px(130, dpi), L.p0_y + L.ctrl_h };
    SetTextColor(mem_dc, COLOR_TEXT_LABEL);
    DrawTextW(mem_dc, tr("settings.preset"), -1, &rc_lbl_preset, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_tm = { L.c2_x + scale_px(14, dpi), L.p1_y, L.c2_x + scale_px(130, dpi), L.p1_y + L.ctrl_h };
    SetTextColor(mem_dc, adv_lbl_color);
    DrawTextW(mem_dc, tr("settings.mode"), -1, &rc_lbl_tm, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    int tm_sel_paint = static_cast<int>(SendMessageW(state->h_combo_trig_mode, CB_GETCURSEL, 0, 0));
    FrameTriggerMode mode_paint = (tm_sel_paint == 1) ? FrameTriggerMode::DYNAMIC_ONLY : ((tm_sel_paint == 2) ? FrameTriggerMode::STATIC_ONLY : FrameTriggerMode::HYBRID);

    COLORREF prof_lbl_color = (mode_paint != FrameTriggerMode::STATIC_ONLY) ? COLOR_TEXT_LABEL : COLOR_TEXT_MUTED;
    SetTextColor(mem_dc, prof_lbl_color);
    RECT rc_lbl_prof = { L.c2_x + scale_px(14, dpi), L.p2_y, L.c2_x + scale_px(130, dpi), L.p2_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.profile"), -1, &rc_lbl_prof, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SetTextColor(mem_dc, adv_lbl_color);
    RECT rc_lbl_fps = { L.c2_x + scale_px(14, dpi), L.p3_y, L.c2_x + scale_px(130, dpi), L.p3_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.fps_floor"), -1, &rc_lbl_fps, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui);
    RECT rc_lbl_fps_unit = { L.c2_x + scale_px(190, dpi), L.p3_y, L.c2_x + L.c2_w - scale_px(14, dpi), L.p3_y + L.ctrl_h };

    wchar_t fps_cur_buf[64]{};
    GetWindowTextW(state->h_edit_target_fps, fps_cur_buf, 64);
    std::wstring w_fps_cur(fps_cur_buf);
    size_t cur_start = w_fps_cur.find_first_not_of(L" \t\r\n");
    size_t cur_end = w_fps_cur.find_last_not_of(L" \t\r\n");
    if (cur_start == std::wstring::npos) {
        w_fps_cur.clear();
    } else {
        w_fps_cur = w_fps_cur.substr(cur_start, cur_end - cur_start + 1);
    }

    if (is_auto_text(w_fps_cur)) {
        SetTextColor(mem_dc, COLOR_TEXT_MUTED);
        const int hz = (state->detected_display.refresh_rate_hz > 0.0 && !std::isnan(state->detected_display.refresh_rate_hz))
            ? static_cast<int>(std::round(state->detected_display.refresh_rate_hz))
            : 60;
        const std::wstring hint_str = trf(state->target_pid != 0 ? "settings.fps_auto_target" : "settings.fps_auto_primary", { { "hz", hz } });
        DrawTextW(mem_dc, hint_str.c_str(), -1, &rc_lbl_fps_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    } else {
        std::wstring w_fps_chk = w_fps_cur;
        std::replace(w_fps_chk.begin(), w_fps_chk.end(), L',', L'.');
        wchar_t* end_chk = nullptr;
        _locale_t c_locale = get_cached_c_locale();
        double target_fps_val = c_locale
            ? _wcstod_l(w_fps_chk.c_str(), &end_chk, c_locale)
            : wcstod(w_fps_chk.c_str(), &end_chk);
        if (target_fps_val > 83.0) {
            SetTextColor(mem_dc, COLOR_TEXT_MUTED);
            DrawTextW(mem_dc, tr("settings.fps_high"), -1, &rc_lbl_fps_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else {
            SetTextColor(mem_dc, COLOR_TEXT_MUTED);
            DrawTextW(mem_dc, tr("settings.fps_manual"), -1, &rc_lbl_fps_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }

    COLORREF spike_lbl_col = (state->advanced_unlocked && state->current_profile == PacingProfile::CUSTOM && mode_paint != FrameTriggerMode::STATIC_ONLY) ? COLOR_TEXT_LABEL : COLOR_TEXT_MUTED;
    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, spike_lbl_col);

    RECT rc_lbl_sm = { L.c2_x + scale_px(14, dpi), L.p4_y, L.sm_edit_x - scale_px(4, dpi), L.p4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.spike"), -1, &rc_lbl_sm, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_md = { L.c2_x + scale_px(234, dpi), L.p4_y, L.md_edit_x - scale_px(4, dpi), L.p4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.delta"), -1, &rc_lbl_md, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui);
    SetTextColor(mem_dc, COLOR_TEXT_MUTED);
    RECT rc_lbl_sm_unit = { L.sm_edit_x + L.th_pacing_w + scale_px(6, dpi), L.p4_y, L.c2_x + scale_px(228, dpi), L.p4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.range_spike"), -1, &rc_lbl_sm_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_md_unit = { L.md_edit_x + L.th_pacing_w + scale_px(6, dpi), L.p4_y, L.c2_x + L.c2_w - scale_px(6, dpi), L.p4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.range_delta"), -1, &rc_lbl_md_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, adv_lbl_color);
    DrawTextW(mem_dc, tr("settings.judder"), -1, &state->rc_lbl_judder, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    COLORREF jud_lbl_col = (state->advanced_unlocked && state->current_preset == DetectionPreset::CUSTOM && (SendMessageW(state->h_chk_judder, BM_GETCHECK, 0, 0) == BST_CHECKED)) ? COLOR_TEXT_LABEL : COLOR_TEXT_MUTED;
    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, jud_lbl_col);

    RECT rc_lbl_jalt = { L.c2_x + scale_px(234, dpi), L.p6_jud_y, L.j_edit_x - scale_px(4, dpi), L.p6_jud_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.judder_count"), -1, &rc_lbl_jalt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui);
    SetTextColor(mem_dc, COLOR_TEXT_MUTED);
    RECT rc_lbl_jalt_unit = { L.j_edit_x + L.th_pacing_w + scale_px(6, dpi), L.p6_jud_y, L.c2_x + L.c2_w - scale_px(10, dpi), L.p6_jud_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.range_judder"), -1, &rc_lbl_jalt_unit, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, COLOR_TEXT_LABEL);
    DrawTextW(mem_dc, tr("settings.transition"), -1, &state->rc_lbl_transition_salience, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    // Card 4 Labels (Kernel & System Anomaly Thresholds)
    SelectObject(mem_dc, f_ui_sm_bold);
    SetTextColor(mem_dc, COLOR_TEXT_MUTED);

    RECT rc_sub_cpu = { L.c4_x + scale_px(14, dpi), L.c4_y + L.scale_y(30), L.c4_x + scale_px(220, dpi), L.c4_y + L.scale_y(46) };
    DrawTextW(mem_dc, tr("settings.group_cpu"), -1, &rc_sub_cpu, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT rc_sub_mem = { L.c4_x + scale_px(234, dpi), L.c4_y + L.scale_y(30), L.c4_x + L.c4_w - scale_px(14, dpi), L.c4_y + L.scale_y(46) };
    DrawTextW(mem_dc, tr("settings.group_memory"), -1, &rc_sub_mem, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(mem_dc, f_ui_bold);
    SetTextColor(mem_dc, adv_lbl_color);

    // Left Sub-Column Labels (CPU & GPU Pipeline)
    int col1_lbl_x = L.c4_x + scale_px(14, dpi);
    int col1_lbl_w = scale_px(116, dpi);

    RECT rc_lbl_dpc = { col1_lbl_x, L.k1_y, col1_lbl_x + col1_lbl_w, L.k1_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.dpc"), -1, &rc_lbl_dpc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_isr = { col1_lbl_x, L.k2_y, col1_lbl_x + col1_lbl_w, L.k2_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.isr"), -1, &rc_lbl_isr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_cs = { col1_lbl_x, L.k3_y, col1_lbl_x + col1_lbl_w, L.k3_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.cswitch"), -1, &rc_lbl_cs, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_smi = { col1_lbl_x, L.k4_y, col1_lbl_x + col1_lbl_w, L.k4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.smi"), -1, &rc_lbl_smi, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_d3d12 = { col1_lbl_x, L.k5_y, col1_lbl_x + col1_lbl_w, L.k5_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.pso"), -1, &rc_lbl_d3d12, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    // Right Sub-Column Labels (Memory & Storage)
    int col2_lbl_x = L.c4_x + scale_px(234, dpi);
    int col2_lbl_w = scale_px(116, dpi);

    RECT rc_lbl_disk = { col2_lbl_x, L.k1_y, col2_lbl_x + col2_lbl_w, L.k1_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.disk"), -1, &rc_lbl_disk, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_mem_alloc = { col2_lbl_x, L.k2_y, col2_lbl_x + col2_lbl_w, L.k2_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.mem_alloc"), -1, &rc_lbl_mem_alloc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_mem_trim = { col2_lbl_x, L.k3_y, col2_lbl_x + col2_lbl_w, L.k3_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.mem_trim"), -1, &rc_lbl_mem_trim, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_mem_phys = { col2_lbl_x, L.k4_y, col2_lbl_x + col2_lbl_w, L.k4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.mem_phys"), -1, &rc_lbl_mem_phys, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_lbl_vram = { col2_lbl_x, L.k5_y, col2_lbl_x + col2_lbl_w, L.k5_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.vram"), -1, &rc_lbl_vram, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    // Unit Labels
    SelectObject(mem_dc, f_ui);
    SetTextColor(mem_dc, COLOR_TEXT_MUTED);

    int col1_unit_x = L.c4_x + scale_px(192, dpi);
    int col2_unit_x = L.c4_x + scale_px(412, dpi);

    RECT rc_u_dpc = { col1_unit_x, L.k1_y, col1_unit_x + scale_px(26, dpi), L.k1_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.us"), -1, &rc_u_dpc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_isr = { col1_unit_x, L.k2_y, col1_unit_x + scale_px(26, dpi), L.k2_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.us"), -1, &rc_u_isr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_cs = { col1_unit_x, L.k3_y, col1_unit_x + scale_px(26, dpi), L.k3_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.ms"), -1, &rc_u_cs, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_smi = { col1_unit_x, L.k4_y, col1_unit_x + scale_px(26, dpi), L.k4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.ms"), -1, &rc_u_smi, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_pso = { col1_unit_x, L.k5_y, col1_unit_x + scale_px(26, dpi), L.k5_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.ms"), -1, &rc_u_pso, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_disk = { col2_unit_x, L.k1_y, col2_unit_x + scale_px(28, dpi), L.k1_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.ms"), -1, &rc_u_disk, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_alloc = { col2_unit_x, L.k2_y, col2_unit_x + scale_px(28, dpi), L.k2_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.mb"), -1, &rc_u_alloc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_trim = { col2_unit_x, L.k3_y, col2_unit_x + scale_px(28, dpi), L.k3_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.mb"), -1, &rc_u_trim, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_phys = { col2_unit_x, L.k4_y, col2_unit_x + scale_px(28, dpi), L.k4_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.us"), -1, &rc_u_phys, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    RECT rc_u_vram = { col2_unit_x, L.k5_y, col2_unit_x + scale_px(28, dpi), L.k5_y + L.ctrl_h };
    DrawTextW(mem_dc, tr("settings.mb"), -1, &rc_u_vram, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}


static LRESULT CALLBACK SettingsContentWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (uMsg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return 0;
        }

        case WM_COMMAND:
        case WM_DRAWITEM:
        case WM_MEASUREITEM:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORBTN: {
            return SendMessageW(GetParent(hwnd), uMsg, wParam, lParam);
        }

        case WM_VSCROLL:
        case WM_HSCROLL:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            scroll_view_on_message(hwnd, uMsg, wParam, lParam);
            return 0;

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            if (state) {
                const ScrollState view = scroll_view_state(hwnd);
                POINT pt = {
                    static_cast<LONG>(static_cast<short>(LOWORD(lParam))) + view.x,
                    static_cast<LONG>(static_cast<short>(HIWORD(lParam))) + view.y
                };
                if (PtInRect(&state->rc_lbl_snd, pt)) {
                    BOOL cur = (SendMessageW(state->h_chk_sound, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_sound, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                } else if (PtInRect(&state->rc_lbl_aud, pt)) {
                    BOOL cur = (SendMessageW(state->h_chk_audio, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_audio, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                } else if (PtInRect(&state->rc_lbl_network, pt)) {
                    BOOL cur = (SendMessageW(state->h_chk_network, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_network, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                    update_settings_dependencies(state);
                } else if (PtInRect(&state->rc_lbl_pc_info, pt) && IsWindowEnabled(state->h_chk_pc_info)) {
                    BOOL cur = (SendMessageW(state->h_chk_pc_info, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_pc_info, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                } else if (PtInRect(&state->rc_lbl_auto_save, pt)) {
                    BOOL cur = (SendMessageW(state->h_chk_auto_save, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_auto_save, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                    update_settings_dependencies(state);
                    InvalidateRect(hwnd, NULL, TRUE);
                } else if (PtInRect(&state->rc_lbl_osd, pt)) {
                    BOOL cur = (SendMessageW(state->h_chk_osd, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_osd, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                    update_settings_dependencies(state);
                    InvalidateRect(hwnd, NULL, TRUE);
                } else if (PtInRect(&state->rc_lbl_judder, pt) && state->advanced_unlocked) {
                    BOOL cur = (SendMessageW(state->h_chk_judder, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_judder, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                    update_settings_dependencies(state);
                    InvalidateRect(hwnd, NULL, TRUE);
                } else if (PtInRect(&state->rc_lbl_transition_salience, pt)) {
                    BOOL cur = (SendMessageW(state->h_chk_transition_salience, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(state->h_chk_transition_salience, BM_SETCHECK, cur ? BST_UNCHECKED : BST_CHECKED, 0);
                }
            }
            return 0;
        }

        case WM_ERASEBKGND: {
            return 1;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);

            // 中身の全体を描いてから、スクロールした分だけずらして写す
            const ScrollState view = scroll_view_state(hwnd);
            const RECT full_rc = { 0, 0, view.width, view.height };

            MemoryPaintDC mem_dc(hdc, view.width, view.height, view.x, view.y);
            HBRUSH old_br = static_cast<HBRUSH>(SelectObject(mem_dc, g_theme.br_card));
            HPEN old_pen = static_cast<HPEN>(SelectObject(mem_dc, g_theme.pen_card_border));
            HFONT old_font = static_cast<HFONT>(GetCurrentObject(mem_dc, OBJ_FONT));

            FillRect(mem_dc, &full_rc, g_theme.br_bg);
            SetBkMode(mem_dc, TRANSPARENT);

            if (state) {
                const SettingsLayout L = compute_settings_layout(GetParent(hwnd), state->dpi, view.width);
                paint_settings_cards(mem_dc, L, state);
            }

            mem_dc.blit();
            SelectObject(mem_dc, old_br);
            SelectObject(mem_dc, old_pen);
            SelectObject(mem_dc, old_font);

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DESTROY: {
            scroll_view_forget(hwnd);
            EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL {
                RemovePropW(child, L"OnCard");
                RemovePropW(child, L"OnHeader");
                return TRUE;
            }, 0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static LRESULT CALLBACK SettingsWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (uMsg) {
        case WM_CLOSE: {
            dismiss_modal_dialog(hwnd);
            return 0;
        }
        case WM_CREATE: {
            state = new SettingsDialogState();
            UINT dlg_dpi = GetDpiForWindow(hwnd);
            if (dlg_dpi == 0) dlg_dpi = g_current_dpi ? g_current_dpi : 96;
            state->dpi = dlg_dpi;
            SettingsDialogFonts init_fonts = create_settings_dialog_fonts(state->dpi);
            state->font_ui = init_fonts.ui;
            state->font_ui_bold = init_fonts.ui_bold;
            state->font_ui_sm_bold = init_fonts.ui_sm_bold;
            HFONT f_ui = state->font_ui ? state->font_ui : g_font_ui;
            HFONT f_ui_bold = state->font_ui_bold ? state->font_ui_bold : g_font_ui_bold;

            HWND hContent = hwnd;
            {
                ScopedNotificationSuppressor suppress_guard(state->suppress_change_notification);
                GuiConfig active_cfg = read_gui_config();
                state->target_pid = active_cfg.target_pid;
                state->detected_display = query_display_refresh_info(state->target_pid);
                state->smi_threshold_manual = g_settings_config.smi_threshold_manual;
                state->smi_edited_by_user = false;
                state->min_report_severity = g_settings_config.min_report_severity;
                state->judder_swing_ratio = g_settings_config.judder_swing_ratio;
                state->dwm_min_missed_vblanks = g_settings_config.dwm_min_missed_vblanks;
                state->kernel_frame_stall_min_missed_vblanks = g_settings_config.kernel_frame_stall_min_missed_vblanks;
                state->hotkey_vk = g_hotkey_vk;
                state->hotkey_mods = g_hotkey_mods;
                state->advanced_unlocked = g_advanced_unlocked;
                state->osd_duration_ms = g_settings_config.osd_duration_ms;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));

                HINSTANCE hInst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
                state->h_content = CreateWindowExW(
                    WS_EX_CONTROLPARENT,
                    L"StuttometerSettingsContentClass",
                    L"",
                    WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                    0, 0, 0, 0,
                    hwnd, NULL, hInst, state
                );
                if (state->h_content) {
                    apply_control_dark_theme(state->h_content);
                    hContent = state->h_content;
                }

            // Preferences Controls
            std::wstring hk_str = format_hotkey_display(state->hotkey_mods, state->hotkey_vk);
            state->h_hotkey_edit = CreateWindowExW(0, L"EDIT", hk_str.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_CENTER | ES_READONLY, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_HOTKEY_EDIT, NULL, NULL);
            SendMessageW(state->h_hotkey_edit, WM_SETFONT, (WPARAM)f_ui_bold, TRUE);
            SetWindowSubclass(state->h_hotkey_edit, SettingsHotkeySubclassProc, IDC_SET_HOTKEY_EDIT, reinterpret_cast<DWORD_PTR>(state));

            int scale_idx = (g_settings_config.ui_scale >= 1.375) ? 2 : ((g_settings_config.ui_scale >= 1.125) ? 1 : 0);
            state->h_combo_ui_scale = create_dropdown(hContent, IDC_SET_COMBO_UI_SCALE,
                { tr("settings.scale_small"), tr("settings.scale_medium"), tr("settings.scale_large") }, scale_idx);

            // 言語(名前は、それぞれの言語で表示する)
            state->h_combo_language = create_dropdown(hContent, IDC_SET_COMBO_LANGUAGE, {}, -1);
            for (const i18n::LanguageInfo& language : i18n::available_languages()) {
                const LRESULT index = SendMessageW(state->h_combo_language, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(language.name.c_str()));
                if (index < 0) continue;
                state->language_ids.push_back(language.id);
                if (language.id == i18n::current_language().id) {
                    SendMessageW(state->h_combo_language, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
                }
            }

            state->h_chk_sound     = create_checkbox(hContent, IDC_SET_CHK_SOUND,     g_sound_cues_enabled);
            state->h_chk_audio     = create_checkbox(hContent, IDC_SET_CHK_AUDIO,     g_settings_config.enable_audio);
            state->h_chk_network   = create_checkbox(hContent, IDC_SET_CHK_NETWORK,   g_settings_config.enable_network);
            state->h_combo_network_delay = create_dropdown(hContent, IDC_SET_COMBO_NETWORK_DELAY, {}, -1);
            for (const uint32_t milliseconds : NETWORK_DELAY_MS_CHOICES) {
                SendMessageW(state->h_combo_network_delay, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(trf("settings.network_delay", { { "ms", milliseconds } }).c_str()));
            }
            SendMessageW(state->h_combo_network_delay, CB_SETCURSEL,
                static_cast<WPARAM>(nearest_choice(NETWORK_DELAY_MS_CHOICES, g_settings_config.network_delay_ms)), 0);
            state->h_chk_auto_save = create_checkbox(hContent, IDC_SET_CHK_AUTO_SAVE, !g_settings_config.output_dir.empty());

            int as_mode_idx = (g_settings_config.auto_save_mode == AutoSaveMode::SESSION_BUNDLE) ? 1 : 0;
            state->h_combo_auto_save_mode = create_dropdown(hContent, IDC_SET_COMBO_AUTO_SAVE_MODE,
                { tr("settings.save_each"), tr("settings.save_session") },
                as_mode_idx);

            // 初めの保存先の時は、欄を空にして、薄い文字で初めの保存先を表示する
            const bool default_save_dir = g_settings_config.auto_save_default_dir || g_settings_config.output_dir == resolve_default_reports_dir();
            state->h_edit_auto_save = CreateWindowExW(0, L"EDIT", default_save_dir ? L"" : g_settings_config.output_dir.c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
                0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_EDIT_AUTO_SAVE, NULL, NULL);
            SendMessageW(state->h_edit_auto_save, WM_SETFONT, (WPARAM)f_ui, TRUE);
            SetWindowSubclass(state->h_edit_auto_save, EditCenteredSubclassProc, IDC_SET_EDIT_AUTO_SAVE, 0);
            SendMessageW(state->h_edit_auto_save, EM_SETCUEBANNER, (WPARAM)FALSE, (LPARAM)tr("settings.save_dir_default"));

            state->h_btn_browse_auto_save = create_owner_button(hContent, IDC_SET_BTN_BROWSE_AUTO_SAVE, tr("settings.browse"), BtnStyle::QuickAction, true);

            state->keep_files = g_settings_config.auto_save_keep_files;
            state->keep_reports = g_settings_config.auto_save_keep_reports;
            state->h_combo_max_file = create_dropdown(hContent, IDC_SET_COMBO_MAX_FILE, {}, -1);
            for (const uint32_t megabytes : AUTO_SAVE_FILE_MB_CHOICES) {
                SendMessageW(state->h_combo_max_file, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(size_text(megabytes).c_str()));
            }
            SendMessageW(state->h_combo_max_file, CB_SETCURSEL,
                static_cast<WPARAM>(nearest_choice(AUTO_SAVE_FILE_MB_CHOICES, g_settings_config.auto_save_max_file_mb)), 0);
            state->h_combo_keep = create_dropdown(hContent, IDC_SET_COMBO_KEEP, {}, -1);
            refill_keep_choices(state);
            state->h_chk_pc_info = create_checkbox(hContent, IDC_SET_CHK_PC_INFO, g_settings_config.pc_info_consent == PcInfoConsent::YES);

            state->h_chk_osd = create_checkbox(hContent, IDC_SET_CHK_OSD, g_settings_config.enable_osd);

            int osd_pos_idx = static_cast<int>(g_settings_config.osd_position);
            state->h_combo_osd_pos = create_dropdown(hContent, IDC_SET_COMBO_OSD_POS,
                { tr("settings.top_right"), tr("settings.bottom_right"), tr("settings.top_left"), tr("settings.bottom_left") },
                (osd_pos_idx >= 0 && osd_pos_idx <= 3) ? osd_pos_idx : 0);

            state->h_chk_advanced = create_checkbox(hwnd, IDC_SET_CHK_ADVANCED, state->advanced_unlocked);

            // ETW Trace & Buffer Controls
            state->h_combo_tier = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_COMBO_TIER, NULL, NULL);
            SendMessageW(state->h_combo_tier, WM_SETFONT, (WPARAM)f_ui, TRUE);
            SendMessageW(state->h_combo_tier, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_px(20, state->dpi));
            SendMessageW(state->h_combo_tier, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_px(22, state->dpi));
            SendMessageW(state->h_combo_tier, CB_ADDSTRING, 0, (LPARAM)tr("settings.tier_standard"));
            SendMessageW(state->h_combo_tier, CB_ADDSTRING, 0, (LPARAM)tr("settings.tier_full"));
            SendMessageW(state->h_combo_tier, CB_ADDSTRING, 0, (LPARAM)tr("settings.tier_minimal"));
            // Legacy "extended" is normalized to canonical "full" on settings load.
            int tier_sel = stuttometer::is_full_provider_tier(g_settings_config.provider_tier)
                ? 1
                : (stuttometer::is_minimal_provider_tier(g_settings_config.provider_tier) ? 2 : 0);
            SendMessageW(state->h_combo_tier, CB_SETCURSEL, tier_sel, 0);
            apply_control_dark_theme(state->h_combo_tier);
            SetWindowSubclass(state->h_combo_tier, DarkComboSubclassProc, IDC_SET_COMBO_TIER, 0);

            const NumericEditDef window_edits[] = {
                { IDC_SET_EDIT_PRE_WIN,  g_settings_config.window_pre_ms,  L"%.1f" },
                { IDC_SET_EDIT_POST_WIN, g_settings_config.window_post_ms, L"%.1f" },
                { IDC_SET_EDIT_COOLDOWN, g_settings_config.cooldown_ms,    L"%.0f" },
            };
            HWND* window_handles[] = { &state->h_edit_pre_win, &state->h_edit_post_win, &state->h_edit_cooldown };
            for (size_t i = 0; i < std::size(window_edits); ++i) {
                *window_handles[i] = create_numeric_edit(hContent, window_edits[i], f_ui_bold);
            }

            state->h_combo_buffer = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_COMBO_BUFFER, NULL, NULL);
            SendMessageW(state->h_combo_buffer, WM_SETFONT, (WPARAM)f_ui, TRUE);
            SendMessageW(state->h_combo_buffer, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_px(20, state->dpi));
            SendMessageW(state->h_combo_buffer, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_px(22, state->dpi));

            struct BufOption { uint32_t slots; int megabytes; };
            constexpr BufOption buf_opts[] = {
                { MIN_BUFFER_SLOTS, 4 }, { 131072, 8 }, { DEFAULT_BUFFER_SLOTS, 16 }, { 524288, 33 }, { MAX_BUFFER_SLOTS, 67 }
            };
            int buf_sel_idx = 2;
            for (const BufOption& option : buf_opts) {
                const std::wstring label = trf(
                    option.slots == DEFAULT_BUFFER_SLOTS ? "settings.buffer_item_default" : "settings.buffer_item",
                    { { "count", ui::grouped(option.slots) }, { "mb", option.megabytes } });
                int idx = static_cast<int>(SendMessageW(state->h_combo_buffer, CB_ADDSTRING, 0, (LPARAM)label.c_str()));
                SendMessageW(state->h_combo_buffer, CB_SETITEMDATA, idx, (LPARAM)option.slots);
                if (option.slots == g_settings_config.buffer_slots) buf_sel_idx = idx;
            }
            SendMessageW(state->h_combo_buffer, CB_SETCURSEL, buf_sel_idx, 0);
            apply_control_dark_theme(state->h_combo_buffer);
            SetWindowSubclass(state->h_combo_buffer, DarkComboSubclassProc, IDC_SET_COMBO_BUFFER, 0);

            // 3. Correlation Cutoff Section
            const NumericEditDef cutoff_edits[] = {
                { IDC_SET_EDIT_DPC,          static_cast<double>(g_settings_config.dpc_threshold_us),         L"%u" },
                { IDC_SET_EDIT_ISR,          static_cast<double>(g_settings_config.isr_threshold_us),         L"%u" },
                { IDC_SET_EDIT_DISK,         static_cast<double>(g_settings_config.disk_threshold_ms),        L"%u" },
                { IDC_SET_EDIT_CSWITCH,      static_cast<double>(g_settings_config.cswitch_preempt_ms),       L"%u" },
                { IDC_SET_EDIT_SMI,          g_settings_config.smi_severity_threshold_ms,                     L"%.1f" },
                { IDC_SET_EDIT_MEM_ALLOC,    static_cast<double>(g_settings_config.mem_alloc_threshold_mb),   L"%u" },
                { IDC_SET_EDIT_MEM_TRIM,     static_cast<double>(g_settings_config.mem_trim_threshold_mb),    L"%u" },
                { IDC_SET_EDIT_MEM_PHYS,     static_cast<double>(g_settings_config.mem_physical_latency_us),  L"%u" },
                { IDC_SET_EDIT_D3D12_PSO,    static_cast<double>(g_settings_config.d3d12_pso_threshold_ms),   L"%u" },
                { IDC_SET_EDIT_VRAM_DEMOTED, static_cast<double>(g_settings_config.vram_demoted_threshold_mb), L"%u" },
            };
            HWND* cutoff_handles[] = {
                &state->h_edit_dpc, &state->h_edit_isr, &state->h_edit_disk,
                &state->h_edit_cswitch, &state->h_edit_smi, &state->h_edit_mem_alloc,
                &state->h_edit_mem_trim, &state->h_edit_mem_phys, &state->h_edit_d3d12_pso,
                &state->h_edit_vram_demoted
            };
            for (size_t i = 0; i < std::size(cutoff_edits); ++i) {
                *cutoff_handles[i] = create_numeric_edit(hContent, cutoff_edits[i], f_ui_bold);
            }

            // Frame Pacing & Dynamic Relative Trigger Controls
            state->h_combo_preset = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_COMBO_PRESET, NULL, NULL);
            SendMessageW(state->h_combo_preset, WM_SETFONT, (WPARAM)f_ui, TRUE);
            SendMessageW(state->h_combo_preset, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_px(20, state->dpi));
            SendMessageW(state->h_combo_preset, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_px(22, state->dpi));
            SendMessageW(state->h_combo_preset, CB_ADDSTRING, 0, (LPARAM)tr("settings.preset_balanced"));
            SendMessageW(state->h_combo_preset, CB_ADDSTRING, 0, (LPARAM)tr("settings.preset_competitive"));
            SendMessageW(state->h_combo_preset, CB_ADDSTRING, 0, (LPARAM)tr("settings.preset_conservative"));
            SendMessageW(state->h_combo_preset, CB_ADDSTRING, 0, (LPARAM)tr("settings.preset_forensic"));
            SendMessageW(state->h_combo_preset, CB_ADDSTRING, 0, (LPARAM)tr("settings.preset_custom"));

            state->current_preset = g_settings_config.detection_preset;
            int preset_idx = static_cast<int>(state->current_preset);
            if (preset_idx < 0 || preset_idx > 4) preset_idx = 0;
            SendMessageW(state->h_combo_preset, CB_SETCURSEL, preset_idx, 0);
            apply_control_dark_theme(state->h_combo_preset);
            SetWindowSubclass(state->h_combo_preset, DarkComboSubclassProc, IDC_SET_COMBO_PRESET, 0);

            state->h_combo_trig_mode = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_COMBO_TRIG_MODE, NULL, NULL);
            SendMessageW(state->h_combo_trig_mode, WM_SETFONT, (WPARAM)f_ui, TRUE);
            SendMessageW(state->h_combo_trig_mode, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_px(20, state->dpi));
            SendMessageW(state->h_combo_trig_mode, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_px(22, state->dpi));
            SendMessageW(state->h_combo_trig_mode, CB_ADDSTRING, 0, (LPARAM)tr("settings.mode_hybrid"));
            SendMessageW(state->h_combo_trig_mode, CB_ADDSTRING, 0, (LPARAM)tr("settings.mode_dynamic"));
            SendMessageW(state->h_combo_trig_mode, CB_ADDSTRING, 0, (LPARAM)tr("settings.mode_static"));
            int tm_sel = (g_settings_config.frame_trigger_mode == FrameTriggerMode::DYNAMIC_ONLY) ? 1 : ((g_settings_config.frame_trigger_mode == FrameTriggerMode::STATIC_ONLY) ? 2 : 0);
            SendMessageW(state->h_combo_trig_mode, CB_SETCURSEL, tm_sel, 0);
            apply_control_dark_theme(state->h_combo_trig_mode);
            SetWindowSubclass(state->h_combo_trig_mode, DarkComboSubclassProc, IDC_SET_COMBO_TRIG_MODE, 0);

            state->h_combo_pacing_profile = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_COMBO_PACING_PROFILE, NULL, NULL);
            SendMessageW(state->h_combo_pacing_profile, WM_SETFONT, (WPARAM)f_ui, TRUE);
            SendMessageW(state->h_combo_pacing_profile, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_px(20, state->dpi));
            SendMessageW(state->h_combo_pacing_profile, CB_SETITEMHEIGHT, (WPARAM)0, (LPARAM)scale_px(22, state->dpi));
            const std::wstring hr_label = trf("settings.profile_high",
                { { "ratio", HIGH_REFRESH_SPIKE_MULTIPLIER, 1 }, { "ms", HIGH_REFRESH_MIN_DELTA_MS, 1 } });
            const std::wstring cons_label = trf("settings.profile_standard",
                { { "ratio", CONSERVATIVE_SPIKE_MULTIPLIER, 1 }, { "ms", CONSERVATIVE_MIN_DELTA_MS, 1 } });
            SendMessageW(state->h_combo_pacing_profile, CB_ADDSTRING, 0, (LPARAM)tr("settings.profile_auto"));
            SendMessageW(state->h_combo_pacing_profile, CB_ADDSTRING, 0, (LPARAM)hr_label.c_str());
            SendMessageW(state->h_combo_pacing_profile, CB_ADDSTRING, 0, (LPARAM)cons_label.c_str());
            SendMessageW(state->h_combo_pacing_profile, CB_ADDSTRING, 0, (LPARAM)tr("settings.profile_custom"));

            state->current_profile = g_settings_config.pacing_profile;
            state->previous_preset = (g_settings_config.pacing_profile == PacingProfile::CUSTOM)
                                        ? PacingProfile::AUTO_ADAPTIVE
                                        : g_settings_config.pacing_profile;
            state->custom_spike_mult = g_settings_config.spike_multiplier;
            state->custom_min_delta = g_settings_config.min_spike_delta_ms;

            const int prof_idx = profile_to_combo_index(state->current_profile);
            SendMessageW(state->h_combo_pacing_profile, CB_SETCURSEL, prof_idx, 0);
            apply_control_dark_theme(state->h_combo_pacing_profile);
            SetWindowSubclass(state->h_combo_pacing_profile, DarkComboSubclassProc, IDC_SET_COMBO_PACING_PROFILE, 0);

            wchar_t num_buf[64]{};
            if (!g_settings_config.present_threshold_manual) {
                wcsncpy_s(num_buf, tr("settings.auto"), _TRUNCATE);
            } else {
                double fps = (g_settings_config.present_threshold_ms > 0.0 && !std::isnan(g_settings_config.present_threshold_ms))
                    ? (1000.0 / g_settings_config.present_threshold_ms)
                    : 60.0;
                if (std::abs(fps - std::round(fps)) < 0.05) {
                    swprintf_s(num_buf, L"%.0f", fps);
                } else {
                    swprintf_s(num_buf, L"%.2f", fps);
                }
            }
            state->h_edit_target_fps = CreateWindowExW(0, L"EDIT", num_buf, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_CENTER | ES_AUTOHSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_EDIT_TARGET_FPS, NULL, NULL);
            SetWindowSubclass(state->h_edit_target_fps, EditCenteredSubclassProc, IDC_SET_EDIT_TARGET_FPS, 0);
            SendMessageW(state->h_edit_target_fps, WM_SETFONT, (WPARAM)f_ui_bold, TRUE);

            if (state->current_profile == PacingProfile::AUTO_ADAPTIVE) {
                wcsncpy_s(num_buf, tr("settings.auto"), _TRUNCATE);
            } else if (state->current_profile == PacingProfile::HIGH_REFRESH) {
                swprintf_s(num_buf, L"%.1f", HIGH_REFRESH_SPIKE_MULTIPLIER);
            } else if (state->current_profile == PacingProfile::CONSERVATIVE) {
                swprintf_s(num_buf, L"%.1f", CONSERVATIVE_SPIKE_MULTIPLIER);
            } else {
                swprintf_s(num_buf, L"%.1f", state->custom_spike_mult);
            }
            state->h_edit_spike_mult = CreateWindowExW(0, L"EDIT", num_buf, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_CENTER | ES_AUTOHSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_EDIT_SPIKE_MULT, NULL, NULL);
            SetWindowSubclass(state->h_edit_spike_mult, EditCenteredSubclassProc, IDC_SET_EDIT_SPIKE_MULT, 0);
            SendMessageW(state->h_edit_spike_mult, WM_SETFONT, (WPARAM)f_ui_bold, TRUE);

            if (state->current_profile == PacingProfile::AUTO_ADAPTIVE) {
                wcsncpy_s(num_buf, tr("settings.auto"), _TRUNCATE);
            } else if (state->current_profile == PacingProfile::HIGH_REFRESH) {
                swprintf_s(num_buf, L"%.1f", HIGH_REFRESH_MIN_DELTA_MS);
            } else if (state->current_profile == PacingProfile::CONSERVATIVE) {
                swprintf_s(num_buf, L"%.1f", CONSERVATIVE_MIN_DELTA_MS);
            } else {
                swprintf_s(num_buf, L"%.1f", state->custom_min_delta);
            }
            state->h_edit_min_delta = CreateWindowExW(0, L"EDIT", num_buf, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_CENTER | ES_AUTOHSCROLL, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_EDIT_MIN_DELTA, NULL, NULL);
            SetWindowSubclass(state->h_edit_min_delta, EditCenteredSubclassProc, IDC_SET_EDIT_MIN_DELTA, 0);
            SendMessageW(state->h_edit_min_delta, WM_SETFONT, (WPARAM)f_ui_bold, TRUE);

            state->h_lbl_profile_hint = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_LBL_PROFILE_HINT, NULL, NULL);
            SendMessageW(state->h_lbl_profile_hint, WM_SETFONT, (WPARAM)f_ui, TRUE);
            apply_control_dark_theme(state->h_lbl_profile_hint);

            state->h_chk_judder = create_checkbox(hContent, IDC_SET_CHK_JUDDER, g_settings_config.enable_judder_detection);
            state->h_chk_transition_salience = create_checkbox(hContent, IDC_SET_CHK_TRANSITION_SALIENCE, g_settings_config.enable_transition_salience);

            wchar_t jud_buf[16]{};
            swprintf_s(jud_buf, L"%u", static_cast<unsigned>(g_settings_config.judder_min_alternations));
            state->h_edit_judder_min_alt = CreateWindowExW(0, L"EDIT", jud_buf, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_CENTER | ES_AUTOHSCROLL | ES_NUMBER, 0, 0, 0, 0, hContent, (HMENU)(INT_PTR)IDC_SET_EDIT_JUDDER_MIN_ALT, NULL, NULL);
            SetWindowSubclass(state->h_edit_judder_min_alt, EditCenteredSubclassProc, IDC_SET_EDIT_JUDDER_MIN_ALT, 0);
            SendMessageW(state->h_edit_judder_min_alt, WM_SETFONT, (WPARAM)f_ui_bold, TRUE);
            state->custom_judder_min_alt = g_settings_config.judder_min_alternations;

            // 5. Action Buttons Section
            state->h_btn_reset  = create_owner_button(hwnd, IDC_SET_BTN_RESET,  tr("settings.reset"), BtnStyle::SecondarySlate);
            state->h_btn_cancel = create_owner_button(hwnd, IDC_SET_BTN_CANCEL, tr("settings.cancel"),         BtnStyle::SecondarySlate);
            state->h_btn_save   = create_owner_button(hwnd, IDC_SET_BTN_SAVE,   tr("settings.save"),   BtnStyle::PrimaryEmerald);
            }

            if (!state->h_content || !state->h_hotkey_edit || !state->h_chk_sound ||
                !state->h_chk_audio || !state->h_btn_save || !state->h_btn_cancel || !state->h_combo_pacing_profile) {
                OutputDebugStringA("[GUI] Error: Failed to allocate essential controls for Settings dialog.\n");
                return -1;
            }

            settings_dialog_apply_fonts(hwnd);
            layout_settings_controls(hwnd, state);
            update_settings_dependencies(state);

            HWND hwnd_tt = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
                                           WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                           CW_USEDEFAULT, CW_USEDEFAULT,
                                           CW_USEDEFAULT, CW_USEDEFAULT,
                                           hwnd, NULL, (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), NULL);
            if (hwnd_tt) {
                state->h_tooltip = hwnd_tt;
                SetWindowPos(hwnd_tt, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                SendMessageW(hwnd_tt, TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(scale_px(360, state->dpi)));
                auto add_hwnd_tool = [&](HWND hCtrl, const wchar_t* tip_text) {
                    if (!hCtrl || !tip_text) return;
                    TOOLINFOW ti{};
                    ti.cbSize = sizeof(ti);
                    ti.uFlags = TTF_SUBCLASS | TTF_IDISHWND;
                    ti.hwnd = hContent;
                    ti.uId = reinterpret_cast<UINT_PTR>(hCtrl);
                    ti.lpszText = const_cast<LPWSTR>(tip_text);
                    SendMessageW(hwnd_tt, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
                };

                add_hwnd_tool(state->h_combo_buffer, tr("settings.tip_buffer"));
                add_hwnd_tool(state->h_combo_tier, tr("settings.tip_tier"));
                add_hwnd_tool(state->h_edit_dpc, tr("settings.tip_dpc"));
                add_hwnd_tool(state->h_edit_isr, tr("settings.tip_isr"));
                add_hwnd_tool(state->h_edit_disk, tr("settings.tip_disk"));
                add_hwnd_tool(state->h_edit_cswitch, tr("settings.tip_cswitch"));
                add_hwnd_tool(state->h_edit_smi, tr("settings.tip_smi"));
                add_hwnd_tool(state->h_edit_mem_alloc, tr("settings.tip_mem_alloc"));
                add_hwnd_tool(state->h_edit_mem_trim, tr("settings.tip_mem_trim"));
                add_hwnd_tool(state->h_edit_mem_phys, tr("settings.tip_mem_phys"));
                add_hwnd_tool(state->h_edit_d3d12_pso, tr("settings.tip_pso"));
                add_hwnd_tool(state->h_edit_vram_demoted, tr("settings.tip_vram"));
                add_hwnd_tool(state->h_edit_spike_mult, tr("settings.tip_spike"));
                add_hwnd_tool(state->h_edit_min_delta, tr("settings.tip_delta"));
                add_hwnd_tool(state->h_edit_judder_min_alt, tr("settings.tip_judder_count"));
                add_hwnd_tool(state->h_chk_sound, tr("settings.tip_sound"));
                add_hwnd_tool(state->h_chk_audio, tr("settings.tip_audio"));
                add_hwnd_tool(state->h_chk_network, tr("settings.tip_network"));
                add_hwnd_tool(state->h_combo_network_delay, tr("settings.tip_network_delay"));
                add_hwnd_tool(state->h_combo_max_file, tr("settings.tip_max_file"));
                add_hwnd_tool(state->h_combo_keep, tr("settings.tip_keep"));
                add_hwnd_tool(state->h_chk_pc_info, tr("settings.tip_pc_info"));
                add_hwnd_tool(state->h_chk_osd, tr("settings.tip_toast"));
            }

            if (state && state->h_content) {
                EnumChildWindows(state->h_content, [](HWND child, LPARAM) -> BOOL {
                    SetPropW(child, L"OnCard", reinterpret_cast<HANDLE>(1));
                    return TRUE;
                }, 0);
            }

            return 0;
        }

        case WM_SIZE: {
            layout_settings_controls(hwnd, state);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }

        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            if (state && state->h_content) {
                return SendMessageW(state->h_content, uMsg, wParam, lParam);
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            POINT pt = { static_cast<LONG>(static_cast<short>(LOWORD(lParam))), static_cast<LONG>(static_cast<short>(HIWORD(lParam))) };
            if (state && PtInRect(&state->rc_lbl_adv, pt)) {
                toggle_advanced_settings(hwnd, state);
            }
            break;
        }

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

            RECT client_rc;
            GetClientRect(hwnd, &client_rc);
            int width = client_rc.right;
            int height = client_rc.bottom;

            MemoryPaintDC mem_dc(hdc, width, height);
            HBRUSH old_br = static_cast<HBRUSH>(SelectObject(mem_dc, g_theme.br_card));
            HPEN old_pen = static_cast<HPEN>(SelectObject(mem_dc, g_theme.pen_card_border));
            HFONT old_font = static_cast<HFONT>(GetCurrentObject(mem_dc, OBJ_FONT));

            FillRect(mem_dc, &client_rc, g_theme.br_bg);
            SetBkMode(mem_dc, TRANSPARENT);

            if (state) {
                // Footer: Advanced unlock label
                SelectObject(mem_dc, state->font_ui_bold ? state->font_ui_bold : g_font_ui_bold);
                SetTextColor(mem_dc, COLOR_TEXT_LABEL);
                DrawTextW(mem_dc, tr("settings.unlock"), -1, &state->rc_lbl_adv, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }

            mem_dc.blit();
            SelectObject(mem_dc, old_br);
            SelectObject(mem_dc, old_pen);
            SelectObject(mem_dc, old_font);

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CTLCOLORSTATIC: {
            HDC hdcStatic = (HDC)wParam;
            HWND hCtl = (HWND)lParam;
            if (state && hCtl == state->h_chk_advanced) {
                SetBkColor(hdcStatic, COLOR_BG);
                SetTextColor(hdcStatic, COLOR_TEXT_LABEL);
                return (LRESULT)g_theme.br_bg;
            }
            if (state && hCtl == state->h_lbl_profile_hint) {
                SetBkColor(hdcStatic, COLOR_CARD_BG);
                SetTextColor(hdcStatic, COLOR_TEXT_MUTED);
                return (LRESULT)g_theme.br_card;
            }

            if (state && hCtl == state->h_hotkey_edit) {
                SetBkColor(hdcStatic, COLOR_INPUT_BG);
                SetTextColor(hdcStatic, IsWindowEnabled(hCtl) ? COLOR_TEXT_BRIGHT : COLOR_TEXT_MUTED);
                return (LRESULT)g_theme.br_input;
            }

            wchar_t cls_name[32]{};
            GetClassNameW(hCtl, cls_name, 32);
            if (_wcsicmp(cls_name, L"EDIT") == 0) {
                SetBkColor(hdcStatic, COLOR_INPUT_BG);
                SetTextColor(hdcStatic, COLOR_TEXT_MUTED);
                return (LRESULT)g_theme.br_input;
            }

            SetBkColor(hdcStatic, COLOR_CARD_BG);
            SetTextColor(hdcStatic, COLOR_TEXT_PRI);
            return (LRESULT)g_theme.br_card;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = (HDC)wParam;
            HWND hCtl = (HWND)lParam;
            SetBkColor(hdcEdit, COLOR_INPUT_BG);
            if (!IsWindowEnabled(hCtl)) {
                SetTextColor(hdcEdit, COLOR_TEXT_MUTED);
            } else {
                SetTextColor(hdcEdit, COLOR_TEXT_BRIGHT);
            }
            return (LRESULT)g_theme.br_input;
        }

        case WM_CTLCOLORLISTBOX: {
            HDC hdcListBox = (HDC)wParam;
            SetBkColor(hdcListBox, COLOR_INPUT_BG);
            SetTextColor(hdcListBox, COLOR_TEXT_PRI);
            return (LRESULT)g_theme.br_input;
        }

        case WM_CTLCOLORBTN: {
            HWND hCtl = (HWND)lParam;
            SetBkMode((HDC)wParam, TRANSPARENT);
            if (state && hCtl == state->h_chk_advanced) {
                return (LRESULT)g_theme.br_bg;
            }
            return (LRESULT)g_theme.br_card;
        }

        case WM_DPICHANGED: {
            UINT new_dpi = LOWORD(wParam);
            if (new_dpi == 0) new_dpi = 96;
            if (state) {
                state->dpi = new_dpi;
                SettingsDialogFonts old_fonts{ state->font_ui, state->font_ui_bold, state->font_ui_sm_bold };
                SettingsDialogFonts new_fonts = create_settings_dialog_fonts(new_dpi);
                state->font_ui = new_fonts.ui;
                state->font_ui_bold = new_fonts.ui_bold;
                state->font_ui_sm_bold = new_fonts.ui_sm_bold;
                settings_dialog_apply_fonts(hwnd);
                destroy_settings_dialog_fonts(old_fonts);
                if (state->h_tooltip) {
                    SendMessageW(state->h_tooltip, TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(scale_px(360, state->dpi)));
                }
            }
            const RECT* prcNewWindow = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd, NULL,
                prcNewWindow->left,
                prcNewWindow->top,
                prcNewWindow->right - prcNewWindow->left,
                prcNewWindow->bottom - prcNewWindow->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            layout_settings_controls(hwnd, state);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }

        case WM_COMMAND: {
            if (HIWORD(wParam) == CBN_DROPDOWN) {
                HWND h_combo = (HWND)lParam;
                apply_combo_popup_border(h_combo, COLOR_TEXT_LABEL);
                return 0;
            }

            int wmId = LOWORD(wParam);

            if (wmId == IDC_SET_CHK_ADVANCED) {
                toggle_advanced_settings(hwnd, state);
                return 0;
            }

            if (wmId == IDC_SET_COMBO_PRESET && HIWORD(wParam) == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(state->h_combo_preset, CB_GETCURSEL, 0, 0));
                DetectionPreset p = DetectionPreset::BALANCED;
                if (sel == 1) p = DetectionPreset::COMPETITIVE;
                else if (sel == 2) p = DetectionPreset::CONSERVATIVE;
                else if (sel == 3) p = DetectionPreset::FORENSIC;
                else if (sel == 4) p = DetectionPreset::CUSTOM;

                state->current_preset = p;
                if (p != DetectionPreset::CUSTOM) {
                    TriggerConfig tc;
                    GuiConfig gc;
                    apply_detection_preset(p, tc, gc);

                    state->current_profile = gc.pacing_profile;
                    state->previous_preset = gc.pacing_profile;
                    state->min_report_severity = gc.min_report_severity;
                    state->judder_swing_ratio = gc.judder_swing_ratio;
                    state->dwm_min_missed_vblanks = gc.dwm_min_missed_vblanks;
                    state->kernel_frame_stall_min_missed_vblanks = gc.kernel_frame_stall_min_missed_vblanks;
                    SendMessageW(state->h_combo_pacing_profile, CB_SETCURSEL, profile_to_combo_index(gc.pacing_profile), 0);

                    apply_profile_edit_texts(state, gc.pacing_profile);
                    SetWindowTextW(state->h_edit_judder_min_alt, std::to_wstring(gc.judder_min_alternations).c_str());
                } else {
                    state->current_profile = PacingProfile::CUSTOM;
                    SendMessageW(state->h_combo_pacing_profile, CB_SETCURSEL, 3, 0);
                    apply_profile_edit_texts(state, PacingProfile::CUSTOM);
                    SetWindowTextW(state->h_edit_judder_min_alt, std::to_wstring(state->custom_judder_min_alt).c_str());
                }
                update_settings_dependencies(state);
                if (state->h_content) InvalidateRect(state->h_content, NULL, TRUE);
                InvalidateRect(hwnd, NULL, TRUE);
                return 0;
            }

            if (wmId == IDC_SET_COMBO_TRIG_MODE && HIWORD(wParam) == CBN_SELCHANGE) {
                update_settings_dependencies(state);
                if (state->h_content) InvalidateRect(state->h_content, NULL, TRUE);
                InvalidateRect(hwnd, NULL, TRUE);
                return 0;
            }

            if (wmId == IDC_SET_COMBO_PACING_PROFILE && HIWORD(wParam) == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(state->h_combo_pacing_profile, CB_GETCURSEL, 0, 0));
                PacingProfile new_profile = combo_index_to_profile(sel);

                if (new_profile == PacingProfile::CUSTOM) {
                    const DetectionPreset prev_preset = state->current_preset;
                    if (!state->advanced_unlocked) {
                        int res = show_centered_message_box(hwnd,
                            tr("settings.unlock_custom_text"),
                            tr("settings.unlock_title"),
                            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
                        if (!IsWindow(hwnd)) return 0;
                        state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                        if (!state) return 0;
                        if (res == IDYES) {
                            state->advanced_unlocked = true;
                            SendMessageW(state->h_chk_advanced, BM_SETCHECK, BST_CHECKED, 0);
                            state->current_preset = DetectionPreset::CUSTOM;
                            SendMessageW(state->h_combo_preset, CB_SETCURSEL, 4, 0);
                            state->current_profile = PacingProfile::CUSTOM;
                            apply_profile_edit_texts(state, PacingProfile::CUSTOM);
                            SetWindowTextW(state->h_edit_judder_min_alt, std::to_wstring(state->custom_judder_min_alt).c_str());
                        } else {
                            // Revert to previous preset and profile
                            state->current_preset = prev_preset;
                            SendMessageW(state->h_combo_preset, CB_SETCURSEL, static_cast<WPARAM>(prev_preset), 0);
                            SendMessageW(state->h_combo_pacing_profile, CB_SETCURSEL, profile_to_combo_index(state->previous_preset), 0);
                            state->current_profile = state->previous_preset;
                        }
                    } else {
                        state->current_preset = DetectionPreset::CUSTOM;
                        SendMessageW(state->h_combo_preset, CB_SETCURSEL, 4, 0);
                        state->current_profile = PacingProfile::CUSTOM;
                        apply_profile_edit_texts(state, PacingProfile::CUSTOM);
                        SetWindowTextW(state->h_edit_judder_min_alt, std::to_wstring(state->custom_judder_min_alt).c_str());
                    }
                } else {
                    // Non-custom profile selected: check if it diverges from current preset
                    TriggerConfig exp_tc;
                    GuiConfig exp_gc;
                    apply_detection_preset(state->current_preset, exp_tc, exp_gc);
                    if (state->current_preset != DetectionPreset::CUSTOM && exp_gc.pacing_profile != new_profile) {
                        state->current_preset = DetectionPreset::CUSTOM;
                        SendMessageW(state->h_combo_preset, CB_SETCURSEL, 4, 0);
                    }

                    if (state->current_profile == PacingProfile::CUSTOM) {
                        wchar_t cbuf[64]{};
                        GetWindowTextW(state->h_edit_spike_mult, cbuf, 64);
                        std::wstring w_sm(cbuf); std::replace(w_sm.begin(), w_sm.end(), L',', L'.');
                        double v_sm = _wtof(w_sm.c_str());
                        if (v_sm >= 1.2 && v_sm <= 10.0) state->custom_spike_mult = v_sm;

                        GetWindowTextW(state->h_edit_min_delta, cbuf, 64);
                        std::wstring w_md(cbuf); std::replace(w_md.begin(), w_md.end(), L',', L'.');
                        double v_md = _wtof(w_md.c_str());
                        if (v_md >= 1.0 && v_md <= 50.0) state->custom_min_delta = v_md;

                        GetWindowTextW(state->h_edit_judder_min_alt, cbuf, 64);
                        int v_j = _wtoi(cbuf);
                        if (v_j >= 1 && v_j <= 50) state->custom_judder_min_alt = static_cast<uint8_t>(v_j);
                    }
                    state->previous_preset = new_profile;
                    state->current_profile = new_profile;
                    apply_profile_edit_texts(state, new_profile);
                    if (state->current_preset != DetectionPreset::CUSTOM) {
                        TriggerConfig dummy_tc;
                        GuiConfig cur_gc;
                        apply_detection_preset(state->current_preset, dummy_tc, cur_gc);
                        SetWindowTextW(state->h_edit_judder_min_alt, std::to_wstring(cur_gc.judder_min_alternations).c_str());
                    }
                }
                update_settings_dependencies(state);
                if (state->h_content) InvalidateRect(state->h_content, NULL, TRUE);
                InvalidateRect(hwnd, NULL, TRUE);
                return 0;
            }

            if (wmId == IDC_SET_EDIT_TARGET_FPS && HIWORD(wParam) == EN_CHANGE) {
                if (state->h_content) InvalidateRect(state->h_content, NULL, FALSE);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            if (wmId == IDC_SET_EDIT_SMI && HIWORD(wParam) == EN_CHANGE) {
                if (!state->suppress_change_notification) {
                    state->smi_edited_by_user = true;
                }
                if (state->h_content) InvalidateRect(state->h_content, NULL, FALSE);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            if ((wmId == IDC_SET_COMBO_AUTO_SAVE_MODE || wmId == IDC_SET_COMBO_MAX_FILE) && HIWORD(wParam) == CBN_SELCHANGE) {
                refill_keep_choices(state);
                update_settings_dependencies(state);
                return 0;
            }

            if (wmId == IDC_SET_COMBO_KEEP && HIWORD(wParam) == CBN_SELCHANGE) {
                const LRESULT sel = SendMessageW(state->h_combo_keep, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < static_cast<LRESULT>(AUTO_SAVE_KEEP_CHOICES.size())) {
                    (saves_whole_session(state) ? state->keep_files : state->keep_reports) = AUTO_SAVE_KEEP_CHOICES[static_cast<size_t>(sel)];
                }
                return 0;
            }

            if (wmId == IDC_SET_CHK_AUTO_SAVE || wmId == IDC_SET_CHK_OSD || wmId == IDC_SET_CHK_JUDDER || wmId == IDC_SET_CHK_NETWORK) {
                update_settings_dependencies(state);
                if (state->h_content) InvalidateRect(state->h_content, NULL, TRUE);
                InvalidateRect(hwnd, NULL, TRUE);
                return 0;
            }

            if (wmId == IDC_SET_BTN_BROWSE_AUTO_SAVE) {
                std::wstring current(static_cast<size_t>(GetWindowTextLengthW(state->h_edit_auto_save)) + 1, L'\0');
                current.resize(static_cast<size_t>(GetWindowTextW(state->h_edit_auto_save, current.data(), static_cast<int>(current.size()))));
                const std::wstring picked = pick_save_dir(hwnd, current);
                if (!IsWindow(hwnd)) return 0;
                state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                if (!state || picked.empty()) return 0;
                SetWindowTextW(state->h_edit_auto_save, picked.c_str());
                SendMessageW(state->h_chk_auto_save, BM_SETCHECK, BST_CHECKED, 0);
                update_settings_dependencies(state);
                return 0;
            }

            if (wmId == IDC_SET_BTN_RESET) {
                ScopedNotificationSuppressor suppress_guard(state->suppress_change_notification);
                state->defaults_reset = true;
                state->smi_threshold_manual = false;
                state->smi_edited_by_user = false;

                state->hotkey_vk = VK_F11;
                state->hotkey_mods = MOD_CONTROL;
                state->original_hotkey_vk = VK_F11;
                state->original_hotkey_mods = MOD_CONTROL;
                std::wstring hk_str = format_hotkey_display(state->hotkey_mods, state->hotkey_vk);
                SetWindowTextW(state->h_hotkey_edit, hk_str.c_str());

                SendMessageW(state->h_chk_sound, BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(state->h_chk_audio, BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(state->h_chk_network, BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(state->h_combo_network_delay, CB_SETCURSEL, static_cast<WPARAM>(nearest_choice(NETWORK_DELAY_MS_CHOICES, GuiConfig{}.network_delay_ms)), 0);
                // 日本語版の初めの設定(apply_edition_defaults と同じ): 自動で保存・記録1回ごと・初めの保存先
                SendMessageW(state->h_chk_auto_save, BM_SETCHECK, BST_CHECKED, 0);
                SendMessageW(state->h_combo_auto_save_mode, CB_SETCURSEL, 1, 0);
                SetWindowTextW(state->h_edit_auto_save, L"");
                SendMessageW(state->h_combo_max_file, CB_SETCURSEL, static_cast<WPARAM>(nearest_choice(AUTO_SAVE_FILE_MB_CHOICES, GuiConfig{}.auto_save_max_file_mb)), 0);
                state->keep_files = GuiConfig{}.auto_save_keep_files;
                state->keep_reports = GuiConfig{}.auto_save_keep_reports;
                refill_keep_choices(state);
                SendMessageW(state->h_chk_osd, BM_SETCHECK, BST_UNCHECKED, 0);
                SendMessageW(state->h_chk_transition_salience, BM_SETCHECK, BST_UNCHECKED, 0);
                SendMessageW(state->h_combo_osd_pos, CB_SETCURSEL, 0, 0);
                state->osd_duration_ms = 3500;
                SendMessageW(state->h_combo_tier, CB_SETCURSEL, 0, 0);

                SetWindowTextW(state->h_edit_pre_win, L"250.0");
                SetWindowTextW(state->h_edit_post_win, L"30.0");
                SetWindowTextW(state->h_edit_cooldown, L"1000");
                SendMessageW(state->h_combo_buffer, CB_SETCURSEL, 2, 0);

                SetWindowTextW(state->h_edit_dpc, L"1000");
                SetWindowTextW(state->h_edit_isr, L"500");
                SetWindowTextW(state->h_edit_disk, L"20");
                SetWindowTextW(state->h_edit_cswitch, L"5");
                SetWindowTextW(state->h_edit_smi, L"33.3");
                SetWindowTextW(state->h_edit_mem_alloc, L"16");
                SetWindowTextW(state->h_edit_mem_trim, L"4");
                SetWindowTextW(state->h_edit_mem_phys, L"1000");
                SetWindowTextW(state->h_edit_d3d12_pso, L"5");
                SetWindowTextW(state->h_edit_vram_demoted, L"8");

                SendMessageW(state->h_combo_trig_mode, CB_SETCURSEL, 0, 0);

                SetWindowTextW(state->h_edit_target_fps, tr("settings.auto"));
                GuiConfig active_cfg = read_gui_config();
                state->target_pid = active_cfg.target_pid;
                state->detected_display = query_display_refresh_info(state->target_pid);

                state->current_preset = DetectionPreset::BALANCED;
                {
                    TriggerConfig def_tc;
                    GuiConfig def_gc;
                    apply_detection_preset(DetectionPreset::BALANCED, def_tc, def_gc);
                    state->min_report_severity = def_gc.min_report_severity;
                    state->judder_swing_ratio = def_gc.judder_swing_ratio;
                    state->dwm_min_missed_vblanks = def_gc.dwm_min_missed_vblanks;
                    state->kernel_frame_stall_min_missed_vblanks = def_gc.kernel_frame_stall_min_missed_vblanks;
                }
                SendMessageW(state->h_combo_preset, CB_SETCURSEL, 0, 0);
                state->current_profile = PacingProfile::AUTO_ADAPTIVE;
                state->previous_preset = PacingProfile::AUTO_ADAPTIVE;
                state->custom_spike_mult = 2.0;
                state->custom_min_delta = 4.0;
                SendMessageW(state->h_combo_pacing_profile, CB_SETCURSEL, 0, 0);
                SetWindowTextW(state->h_edit_spike_mult, tr("settings.auto"));
                SetWindowTextW(state->h_edit_min_delta, tr("settings.auto"));
                SetWindowTextW(state->h_edit_judder_min_alt, L"5");
                state->custom_judder_min_alt = 5;
                SendMessageW(state->h_chk_judder, BM_SETCHECK, BST_CHECKED, 0);

                SendMessageW(state->h_chk_advanced, BM_SETCHECK, BST_UNCHECKED, 0);
                SendMessageW(state->h_combo_ui_scale, CB_SETCURSEL, 1, 0); // 125%
                // 言語は戻さない(読めない言語になると、設定を直せなくなるため)
                state->advanced_unlocked = false;
                update_settings_dependencies(state);
                RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
                return 0;
            }

            if (wmId == IDC_SET_BTN_CANCEL || wmId == IDCANCEL) {
                dismiss_modal_dialog(hwnd);
                return 0;
            }

            if (wmId == IDC_SET_BTN_SAVE) {
                bool new_present_manual = state->defaults_reset ? false : g_settings_config.present_threshold_manual;
                double new_present_threshold_ms = state->defaults_reset ? stuttometer::DEFAULT_60HZ_VBLANK_MS : g_settings_config.present_threshold_ms;

                if (IsWindowEnabled(state->h_edit_target_fps)) {
                    wchar_t fps_raw_buf[64]{};
                    GetWindowTextW(state->h_edit_target_fps, fps_raw_buf, 64);
                    std::wstring w_fps_input(fps_raw_buf);
                    size_t start = w_fps_input.find_first_not_of(L" \t\r\n");
                    size_t end = w_fps_input.find_last_not_of(L" \t\r\n");
                    if (start == std::wstring::npos) {
                        w_fps_input.clear();
                    } else {
                        w_fps_input = w_fps_input.substr(start, end - start + 1);
                    }
                    std::replace(w_fps_input.begin(), w_fps_input.end(), L',', L'.');

                    if (is_auto_text(w_fps_input)) {
                        new_present_manual = false;
                        new_present_threshold_ms = stuttometer::DEFAULT_60HZ_VBLANK_MS;
                    } else {
                        wchar_t* end_ptr = nullptr;
                        _locale_t c_locale = get_cached_c_locale();
                        double v_fps = c_locale
                            ? _wcstod_l(w_fps_input.c_str(), &end_ptr, c_locale)
                            : wcstod(w_fps_input.c_str(), &end_ptr);
                        if (end_ptr == w_fps_input.c_str() || *end_ptr != L'\0' || std::isnan(v_fps) || std::isinf(v_fps) || v_fps < 10.0 || v_fps > 500.0) {
                            show_centered_message_box(hwnd, tr("settings.invalid_fps"), tr("settings.invalid_title"), MB_OK | MB_ICONWARNING);
                            return 0;
                        }
                        new_present_manual = true;
                        new_present_threshold_ms = fps_to_present_threshold_ms(v_fps);
                    }
                }

                // Strictly validate enabled custom pacing / judder / SMI inputs before mutating g_settings_config
                double new_custom_spike_mult = g_settings_config.spike_multiplier;
                double new_custom_min_delta = g_settings_config.min_spike_delta_ms;
                uint8_t new_custom_judder_alt = g_settings_config.judder_min_alternations;
                double new_smi_threshold_ms = state->defaults_reset ? 33.3 : g_settings_config.smi_severity_threshold_ms;
                bool smi_parsed_ok = false;
                const bool effective_custom_preset =
                    (state->current_preset == DetectionPreset::CUSTOM || state->current_profile == PacingProfile::CUSTOM);
                {
                    _locale_t c_loc = get_cached_c_locale();
                    auto parse_strict_double = [c_loc](HWND h_edit, double min_v, double max_v, double& out_v) -> bool {
                        wchar_t buf[64]{};
                        if (GetWindowTextW(h_edit, buf, 64) <= 0) return false;
                        std::wstring s(buf);
                        size_t a = s.find_first_not_of(L" \t\r\n");
                        if (a == std::wstring::npos) return false;
                        size_t b = s.find_last_not_of(L" \t\r\n");
                        s = s.substr(a, b - a + 1);
                        std::replace(s.begin(), s.end(), L',', L'.');
                        wchar_t* end_p = nullptr;
                        const double v = c_loc ? _wcstod_l(s.c_str(), &end_p, c_loc) : wcstod(s.c_str(), &end_p);
                        if (end_p == s.c_str() || *end_p != L'\0' || std::isnan(v) || std::isinf(v) || v < min_v || v > max_v) {
                            return false;
                        }
                        out_v = v;
                        return true;
                    };
                    auto parse_strict_int = [c_loc](HWND h_edit, long long min_v, long long max_v, long long& out_v) -> bool {
                        wchar_t buf[64]{};
                        if (GetWindowTextW(h_edit, buf, 64) <= 0) return false;
                        std::wstring s(buf);
                        size_t a = s.find_first_not_of(L" \t\r\n");
                        if (a == std::wstring::npos) return false;
                        size_t b = s.find_last_not_of(L" \t\r\n");
                        s = s.substr(a, b - a + 1);
                        wchar_t* end_p = nullptr;
                        const long long v = c_loc ? _wcstoll_l(s.c_str(), &end_p, 10, c_loc) : wcstoll(s.c_str(), &end_p, 10);
                        if (end_p == s.c_str() || *end_p != L'\0' || v < min_v || v > max_v) {
                            return false;
                        }
                        out_v = v;
                        return true;
                    };

                    if (state->current_profile == PacingProfile::CUSTOM) {
                        if (IsWindowEnabled(state->h_edit_spike_mult)) {
                            if (!parse_strict_double(state->h_edit_spike_mult, 1.2, 10.0, new_custom_spike_mult)) {
                                show_centered_message_box(hwnd, tr("settings.invalid_spike"), tr("settings.invalid_title"), MB_OK | MB_ICONWARNING);
                                return 0;
                            }
                        }
                        if (IsWindowEnabled(state->h_edit_min_delta)) {
                            if (!parse_strict_double(state->h_edit_min_delta, 1.0, 50.0, new_custom_min_delta)) {
                                show_centered_message_box(hwnd, tr("settings.invalid_delta"), tr("settings.invalid_title"), MB_OK | MB_ICONWARNING);
                                return 0;
                            }
                        }
                    }
                    if (effective_custom_preset && IsWindowEnabled(state->h_edit_judder_min_alt)) {
                        long long parsed_alt = 0;
                        if (!parse_strict_int(state->h_edit_judder_min_alt, 1, 50, parsed_alt)) {
                            show_centered_message_box(hwnd, tr("settings.invalid_judder"), tr("settings.invalid_title"), MB_OK | MB_ICONWARNING);
                            return 0;
                        }
                        new_custom_judder_alt = static_cast<uint8_t>(parsed_alt);
                    }
                    if (IsWindowEnabled(state->h_edit_smi)) {
                        smi_parsed_ok = read_clamped_edit<double>(state->h_edit_smi, 10.0, 100.0, new_smi_threshold_ms);
                    }
                }

                const bool saved_adv_unlocked = state->advanced_unlocked;
                s_settings_saved = true;
                g_hotkey_vk = state->hotkey_vk;
                g_hotkey_mods = state->hotkey_mods;

                g_sound_cues_enabled = (SendMessageW(state->h_chk_sound, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_settings_config.enable_audio = (SendMessageW(state->h_chk_audio, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_settings_config.enable_network = (SendMessageW(state->h_chk_network, BM_GETCHECK, 0, 0) == BST_CHECKED);
                const LRESULT delay_sel = SendMessageW(state->h_combo_network_delay, CB_GETCURSEL, 0, 0);
                if (delay_sel >= 0 && delay_sel < static_cast<LRESULT>(NETWORK_DELAY_MS_CHOICES.size())) {
                    g_settings_config.network_delay_ms = NETWORK_DELAY_MS_CHOICES[static_cast<size_t>(delay_sel)];
                }
                g_settings_config.enable_osd = (SendMessageW(state->h_chk_osd, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_settings_config.osd_duration_ms = state->osd_duration_ms;
                int pos_sel = static_cast<int>(SendMessageW(state->h_combo_osd_pos, CB_GETCURSEL, 0, 0));
                if (pos_sel >= 0 && pos_sel <= 3) {
                    g_settings_config.osd_position = static_cast<OsdPosition>(pos_sel);
                }

                bool auto_save_checked = (SendMessageW(state->h_chk_auto_save, BM_GETCHECK, 0, 0) == BST_CHECKED);
                int as_mode_sel = static_cast<int>(SendMessageW(state->h_combo_auto_save_mode, CB_GETCURSEL, 0, 0));
                g_settings_config.auto_save_mode = (as_mode_sel == 1)
                    ? AutoSaveMode::SESSION_BUNDLE
                    : AutoSaveMode::PER_TRIGGER;
                g_settings_config.auto_save_max_file_mb = selected_max_file_mb(state);
                g_settings_config.auto_save_keep_files = state->keep_files;
                g_settings_config.auto_save_keep_reports = state->keep_reports;
                if (auto_save_checked) {
                    int len = GetWindowTextLengthW(state->h_edit_auto_save);
                    std::wstring dir_w;
                    if (len > 0) {
                        dir_w.resize(static_cast<size_t>(len) + 1, L'\0');
                        GetWindowTextW(state->h_edit_auto_save, dir_w.data(), len + 1);
                        dir_w.resize(static_cast<size_t>(len));
                        size_t first = dir_w.find_first_not_of(L" \t\r\n");
                        if (first == std::wstring::npos) {
                            dir_w.clear();
                        } else {
                            size_t last = dir_w.find_last_not_of(L" \t\r\n");
                            dir_w = dir_w.substr(first, last - first + 1);
                        }
                    }
                    if (dir_w.empty()) {
                        use_default_save_dir(g_settings_config);
                    } else {
                        auto is_drive_root = [](const std::wstring& s) -> bool {
                            return s.size() == 3 && iswalpha(s[0]) && s[1] == L':' && (s[2] == L'\\' || s[2] == L'/');
                        };
                        while (!dir_w.empty() && (dir_w.back() == L'\\' || dir_w.back() == L'/') && !is_drive_root(dir_w)) {
                            dir_w.pop_back();
                        }
                        g_settings_config.output_dir = dir_w;
                        g_settings_config.auto_save_default_dir = false;
                    }
                } else {
                    g_settings_config.output_dir.clear();
                    g_settings_config.auto_save_default_dir = false;
                }
                if (state->defaults_reset) g_hide_save_notice = false; // 次に起動した時に、保存先の案内を表示する

                // PC とゲームの設定の情報。まだ聞いていなくて、チェックマークも入れていない時は、次に起動した時に聞く
                const PcInfoConsent consent_before = g_settings_config.pc_info_consent;
                if (auto_save_checked) {
                    if (SendMessageW(state->h_chk_pc_info, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                        g_settings_config.pc_info_consent = PcInfoConsent::YES;
                    } else if (consent_before == PcInfoConsent::YES) {
                        g_settings_config.pc_info_consent = PcInfoConsent::NO;
                    }
                }
                const bool pc_info_newly_allowed = g_settings_config.pc_info_consent == PcInfoConsent::YES && consent_before != PcInfoConsent::YES;

                int t_idx = static_cast<int>(SendMessageW(state->h_combo_tier, CB_GETCURSEL, 0, 0));
                if (t_idx == 1) g_settings_config.provider_tier = "full";
                else if (t_idx == 2) g_settings_config.provider_tier = "minimal";
                else g_settings_config.provider_tier = "standard";

                read_clamped_edit<double>  (state->h_edit_pre_win,       50.0,   1000.0,  g_settings_config.window_pre_ms);
                read_clamped_edit<double>  (state->h_edit_post_win,      0.0,    200.0,   g_settings_config.window_post_ms);
                read_clamped_edit<double>  (state->h_edit_cooldown,      100.0,  10000.0, g_settings_config.cooldown_ms);

                int b_sel = static_cast<int>(SendMessageW(state->h_combo_buffer, CB_GETCURSEL, 0, 0));
                LRESULT b_data = SendMessageW(state->h_combo_buffer, CB_GETITEMDATA, b_sel, 0);
                if (b_data >= MIN_BUFFER_SLOTS && b_data <= MAX_BUFFER_SLOTS) {
                    g_settings_config.buffer_slots = static_cast<uint32_t>(b_data);
                }

                read_clamped_edit<uint32_t>(state->h_edit_dpc,           100u,   50000u,  g_settings_config.dpc_threshold_us);
                read_clamped_edit<uint32_t>(state->h_edit_isr,           50u,    50000u,  g_settings_config.isr_threshold_us);
                read_clamped_edit<uint32_t>(state->h_edit_disk,          1u,     1000u,   g_settings_config.disk_threshold_ms);
                read_clamped_edit<uint32_t>(state->h_edit_cswitch,       1u,     500u,    g_settings_config.cswitch_preempt_ms);
                g_settings_config.smi_severity_threshold_ms = new_smi_threshold_ms;
                read_clamped_edit<uint32_t>(state->h_edit_mem_alloc,     1u,     1024u,   g_settings_config.mem_alloc_threshold_mb);
                read_clamped_edit<uint32_t>(state->h_edit_mem_trim,      1u,     1024u,   g_settings_config.mem_trim_threshold_mb);
                read_clamped_edit<uint32_t>(state->h_edit_mem_phys,      50u,    50000u,  g_settings_config.mem_physical_latency_us);
                read_clamped_edit<uint32_t>(state->h_edit_d3d12_pso,     1u,     500u,    g_settings_config.d3d12_pso_threshold_ms);
                read_clamped_edit<uint32_t>(state->h_edit_vram_demoted,  1u,     1024u,   g_settings_config.vram_demoted_threshold_mb);

                int tm_idx = static_cast<int>(SendMessageW(state->h_combo_trig_mode, CB_GETCURSEL, 0, 0));
                if (tm_idx == 1) g_settings_config.frame_trigger_mode = FrameTriggerMode::DYNAMIC_ONLY;
                else if (tm_idx == 2) g_settings_config.frame_trigger_mode = FrameTriggerMode::STATIC_ONLY;
                else g_settings_config.frame_trigger_mode = FrameTriggerMode::HYBRID;

                g_settings_config.present_threshold_ms = new_present_threshold_ms;
                g_settings_config.present_threshold_manual = new_present_manual;
                if (state->smi_edited_by_user && smi_parsed_ok) {
                    g_settings_config.smi_threshold_manual = true;
                } else {
                    g_settings_config.smi_threshold_manual = state->smi_threshold_manual;
                }

                g_settings_config.detection_preset = state->current_preset;
                if (state->current_profile == PacingProfile::CUSTOM) {
                    g_settings_config.detection_preset = DetectionPreset::CUSTOM;
                }
                if (g_settings_config.detection_preset != DetectionPreset::CUSTOM) {
                    TriggerConfig dummy_tc;
                    apply_detection_preset(g_settings_config.detection_preset, dummy_tc, g_settings_config);
                } else {
                    g_settings_config.min_report_severity = state->min_report_severity;
                    g_settings_config.judder_swing_ratio = state->judder_swing_ratio;
                    g_settings_config.dwm_min_missed_vblanks = state->dwm_min_missed_vblanks;
                    g_settings_config.kernel_frame_stall_min_missed_vblanks = state->kernel_frame_stall_min_missed_vblanks;
                }

                g_settings_config.pacing_profile = state->current_profile;
                if (state->current_profile == PacingProfile::CUSTOM) {
                    g_settings_config.spike_multiplier = new_custom_spike_mult;
                    g_settings_config.min_spike_delta_ms = new_custom_min_delta;
                } else if (state->current_profile == PacingProfile::HIGH_REFRESH) {
                    g_settings_config.spike_multiplier = HIGH_REFRESH_SPIKE_MULTIPLIER;
                    g_settings_config.min_spike_delta_ms = HIGH_REFRESH_MIN_DELTA_MS;
                } else if (state->current_profile == PacingProfile::CONSERVATIVE) {
                    g_settings_config.spike_multiplier = CONSERVATIVE_SPIKE_MULTIPLIER;
                    g_settings_config.min_spike_delta_ms = CONSERVATIVE_MIN_DELTA_MS;
                } else {
                    g_settings_config.spike_multiplier = DEFAULT_SPIKE_MULTIPLIER;
                    g_settings_config.min_spike_delta_ms = DEFAULT_MIN_SPIKE_DELTA_MS;
                }
                if (g_settings_config.detection_preset == DetectionPreset::CUSTOM) {
                    g_settings_config.judder_min_alternations = new_custom_judder_alt;
                }

                g_settings_config.enable_judder_detection = (SendMessageW(state->h_chk_judder, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_settings_config.enable_transition_salience = (SendMessageW(state->h_chk_transition_salience, BM_GETCHECK, 0, 0) == BST_CHECKED);

                int scale_sel = static_cast<int>(SendMessageW(state->h_combo_ui_scale, CB_GETCURSEL, 0, 0));
                g_settings_config.ui_scale = (scale_sel == 2) ? 1.5 : ((scale_sel == 1) ? 1.25 : 1.0);

                // 言語。字の形も変わるので、メインの画面の字を作り直す前に反映する。
                const LRESULT language_sel = SendMessageW(state->h_combo_language, CB_GETCURSEL, 0, 0);
                if (language_sel >= 0 && language_sel < static_cast<LRESULT>(state->language_ids.size())) {
                    const std::string& language_id = state->language_ids[static_cast<size_t>(language_sel)];
                    if (language_id != i18n::current_language().id) {
                        g_language = language_id;
                        apply_language_setting();
                    }
                }

                if (g_hwnd_main && IsWindow(g_hwnd_main)) {
                    UnregisterHotKey(g_hwnd_main, ID_HOTKEY_TOGGLE_CAPTURE);
                    if (!RegisterHotKey(g_hwnd_main, ID_HOTKEY_TOGGLE_CAPTURE, g_hotkey_mods | MOD_NOREPEAT, g_hotkey_vk)) {
                        append_engine_log(L"[WARN] Hotkey " + format_hotkey_display(g_hotkey_mods, g_hotkey_vk) + L" is in use by another application.");
                        show_centered_message_box(hwnd, trf("settings.hotkey_taken_text", { { "key", format_hotkey_display(g_hotkey_mods, g_hotkey_vk) } }).c_str(), tr("settings.hotkey_taken_title"), MB_OK | MB_ICONWARNING);
                        if (!IsWindow(hwnd)) return 0;
                    }

                    if (g_hwnd_main && IsWindow(g_hwnd_main)) {
                        UINT main_dpi = GetDpiForWindow(g_hwnd_main);
                        if (main_dpi == 0) main_dpi = 96;
                        const RECT work_area = work_area_of(g_hwnd_main);
                        apply_effective_ui_scale(g_settings_config.ui_scale, main_dpi, work_area, MAIN_WINDOW_STYLE);
                        create_theme_fonts(main_dpi);
                        apply_fonts_to_main_controls();
                        g_osd_toast.hide();

                        DWORD dwStyle = static_cast<DWORD>(GetWindowLongPtrW(g_hwnd_main, GWL_STYLE));
                        DWORD dwExStyle = static_cast<DWORD>(GetWindowLongPtrW(g_hwnd_main, GWL_EXSTYLE));
                        const SIZE win = fit_window_size(scale_px(MAIN_BASE_CLIENT_W, main_dpi), scale_px(MAIN_BASE_CLIENT_H, main_dpi),
                                                         dwStyle, dwExStyle, main_dpi, work_area);
                        const int win_w = win.cx;
                        const int win_h = win.cy;

                        RECT rc_cur{};
                        GetWindowRect(g_hwnd_main, &rc_cur);
                        const int cur_w = rc_cur.right - rc_cur.left;
                        const int cur_h = rc_cur.bottom - rc_cur.top;
                        int pos_x = rc_cur.left;
                        int pos_y = rc_cur.top;
                        if (work_area.right > work_area.left && work_area.bottom > work_area.top) {
                            if (win_w != cur_w || win_h != cur_h) {
                                pos_x = work_area.left + ((work_area.right - work_area.left) - win_w) / 2;
                                pos_y = work_area.top + ((work_area.bottom - work_area.top) - win_h) / 2;
                            }
                            if (pos_x + win_w > work_area.right)  pos_x = work_area.right - win_w;
                            if (pos_y + win_h > work_area.bottom) pos_y = work_area.bottom - win_h;
                            if (pos_x < work_area.left) pos_x = work_area.left;
                            if (pos_y < work_area.top)  pos_y = work_area.top;
                        }
                        SetWindowPos(g_hwnd_main, NULL, pos_x, pos_y, win_w, win_h, SWP_NOZORDER | SWP_NOACTIVATE);

                        update_metrics_text();
                        relayout_main_window();
                        if (g_h_list_stutters) InvalidateRect(g_h_list_stutters, NULL, TRUE);
                        InvalidateRect(g_hwnd_main, NULL, TRUE);
                    }
                }

                g_advanced_unlocked = saved_adv_unlocked;
                save_user_settings();
                if (pc_info_newly_allowed && g_controller) g_controller->save_pc_info_now(read_gui_config());
                dismiss_modal_dialog(hwnd);
                return 0;
            }
            break;
        }

        case WM_NCDESTROY: {
            g_h_settings_dlg = nullptr;
            if (state) {
                SettingsDialogFonts fonts{ state->font_ui, state->font_ui_bold, state->font_ui_sm_bold };
                destroy_settings_dialog_fonts(fonts);
                state->font_ui = nullptr;
                state->font_ui_bold = nullptr;
                state->font_ui_sm_bold = nullptr;
                delete state;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            break;
        }
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static std::atomic<bool> s_settings_dialog_open{false};

void ShowSettingsDialog(HWND hParent) {
    if (!hParent || !IsWindow(hParent)) return;

    bool expected = false;
    if (!s_settings_dialog_open.compare_exchange_strong(expected, true)) {
        return;
    }
    struct DialogOpenGuard {
        ~DialogOpenGuard() noexcept {
            s_settings_dialog_open.store(false, std::memory_order_release);
        }
    } dialog_open_guard;

    // Temporarily unregister global hotkey while settings dialog is active to allow re-assignment
    UnregisterHotKey(hParent, ID_HOTKEY_TOGGLE_CAPTURE);
    s_settings_saved = false;

    HINSTANCE hInstance = (HINSTANCE)GetWindowLongPtrW(hParent, GWLP_HINSTANCE);

    static bool s_class_registered = false;
    register_window_class_once(s_class_registered, L"StuttometerSettingsWindowClass", SettingsWindowProc, hInstance);
    static bool s_content_class_registered = false;
    register_window_class_once(s_content_class_registered, L"StuttometerSettingsContentClass", SettingsContentWindowProc, hInstance);

    const DWORD dwStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    const DWORD dwExStyle = WS_EX_DLGMODALFRAME;
    const RECT rc = compute_centered_dialog_rect(hParent, SETTINGS_BASE_W, SETTINGS_BASE_H, dwStyle, dwExStyle);

    HWND hSettingsDlg = CreateWindowExW(
        dwExStyle,
        L"StuttometerSettingsWindowClass",
        tr("settings.title"),
        dwStyle,
        rc.left, rc.top,
        rc.right - rc.left, rc.bottom - rc.top,
        hParent, NULL, hInstance, NULL
    );

    if (!hSettingsDlg) {
        if (!RegisterHotKey(hParent, ID_HOTKEY_TOGGLE_CAPTURE, g_hotkey_mods | MOD_NOREPEAT, g_hotkey_vk)) {
            append_engine_log(L"[WARN] Hotkey " + format_hotkey_display(g_hotkey_mods, g_hotkey_vk) + L" is in use by another application.");
        }
        return;
    }
    g_h_settings_dlg = hSettingsDlg;

    const auto quit_code = run_modal_message_loop(hSettingsDlg, hParent);

    if (!quit_code.has_value() && hParent && IsWindow(hParent)) {
        UINT parent_dpi = GetDpiForWindow(hParent);
        if (parent_dpi == 0) parent_dpi = 96;
        if (g_current_dpi != parent_dpi) {
            create_theme_fonts(parent_dpi);
            apply_fonts_to_main_controls();
        }

        if (!s_settings_saved) {
            UnregisterHotKey(hParent, ID_HOTKEY_TOGGLE_CAPTURE);
            if (!RegisterHotKey(hParent, ID_HOTKEY_TOGGLE_CAPTURE, g_hotkey_mods | MOD_NOREPEAT, g_hotkey_vk)) {
                append_engine_log(L"[WARN] Hotkey " + format_hotkey_display(g_hotkey_mods, g_hotkey_vk) + L" is in use by another application.");
            }
            update_metrics_text();
            if (g_h_list_stutters) InvalidateRect(g_h_list_stutters, NULL, TRUE);
            InvalidateRect(hParent, NULL, TRUE);
        }
    }

    if (quit_code.has_value()) {
        PostQuitMessage(*quit_code);
    }
}


void settings_dialog_apply_fonts(HWND hDlg) {
    if (!hDlg || !IsWindow(hDlg)) return;
    auto* state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hDlg, GWLP_USERDATA));
    if (!state) return;

    const UINT dpi = state->dpi;
    HFONT f_ui = state->font_ui ? state->font_ui : g_font_ui;
    HFONT f_ui_bold = state->font_ui_bold ? state->font_ui_bold : g_font_ui_bold;

    struct FontEntry { HWND* handle; HFONT font; bool is_combo; };
    const FontEntry entries[] = {
        { &state->h_hotkey_edit,          f_ui_bold, false },
        { &state->h_combo_ui_scale,       f_ui,      true  },
        { &state->h_combo_language,       f_ui,      true  },
        { &state->h_chk_sound,            f_ui,      false },
        { &state->h_chk_audio,            f_ui,      false },
        { &state->h_chk_network,          f_ui,      false },
        { &state->h_combo_network_delay,  f_ui,      true  },
        { &state->h_chk_auto_save,        f_ui,      false },
        { &state->h_combo_auto_save_mode, f_ui,      true  },
        { &state->h_edit_auto_save,       f_ui,      false },
        { &state->h_btn_browse_auto_save, f_ui_bold, false },
        { &state->h_combo_max_file,       f_ui,      true  },
        { &state->h_combo_keep,           f_ui,      true  },
        { &state->h_chk_pc_info,          f_ui,      false },
        { &state->h_chk_osd,              f_ui,      false },
        { &state->h_combo_osd_pos,        f_ui,      true  },
        { &state->h_chk_advanced,         f_ui,      false },
        { &state->h_combo_tier,           f_ui,      true  },
        { &state->h_edit_pre_win,         f_ui_bold, false },
        { &state->h_edit_post_win,        f_ui_bold, false },
        { &state->h_edit_cooldown,        f_ui_bold, false },
        { &state->h_combo_buffer,         f_ui,      true  },
        { &state->h_edit_dpc,             f_ui_bold, false },
        { &state->h_edit_isr,             f_ui_bold, false },
        { &state->h_edit_disk,            f_ui_bold, false },
        { &state->h_edit_cswitch,         f_ui_bold, false },
        { &state->h_edit_smi,             f_ui_bold, false },
        { &state->h_edit_mem_alloc,       f_ui_bold, false },
        { &state->h_edit_mem_trim,        f_ui_bold, false },
        { &state->h_edit_mem_phys,        f_ui_bold, false },
        { &state->h_edit_d3d12_pso,       f_ui_bold, false },
        { &state->h_edit_vram_demoted,    f_ui_bold, false },
        { &state->h_combo_preset,         f_ui,      true  },
        { &state->h_combo_trig_mode,      f_ui,      true  },
        { &state->h_combo_pacing_profile, f_ui,      true  }, // FIXED: Now scaled on DPI change
        { &state->h_edit_target_fps,      f_ui_bold, false },
        { &state->h_edit_spike_mult,      f_ui_bold, false },
        { &state->h_edit_min_delta,       f_ui_bold, false },
        { &state->h_lbl_profile_hint,     f_ui,      false },
        { &state->h_chk_judder,               f_ui,      false },
        { &state->h_chk_transition_salience,  f_ui,      false },
        { &state->h_edit_judder_min_alt,      f_ui_bold, false },
        { &state->h_btn_reset,            f_ui_bold, false },
        { &state->h_btn_cancel,           f_ui_bold, false },
        { &state->h_btn_save,             f_ui_bold, false },
    };

    for (const auto& e : entries) {
        if (*e.handle) {
            SendMessageW(*e.handle, WM_SETFONT, (WPARAM)e.font, TRUE);
            if (e.is_combo) {
                SendMessageW(*e.handle, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)scale_px(20, dpi));
                SendMessageW(*e.handle, CB_SETITEMHEIGHT, (WPARAM)0,  (LPARAM)scale_px(22, dpi));
            }
        }
    }
}

} // namespace stuttometer::gui
