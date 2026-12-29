// 起動した時に表示する、記録の保存先の案内と、PC とゲームの設定の情報を保存してよいかを聞く画面。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "save_notice.hpp"
#include "gui_state.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/save_dir.hpp"

#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <iterator>
#include <utility>

namespace stuttometer::gui {

namespace {

constexpr int ID_CHANGE_DIR = 101;
constexpr int ID_SAVE_PC_INFO = 102;
constexpr UINT NOTICE_WIDTH = 330; // 案内の幅(Windows の画面の単位)。0 にすると、Windows が決めた狭い幅になる

HWND g_notice = nullptr;      // 表示している案内(か、聞く画面)
bool g_closed_by_key = false; // 開始/停止キーで閉じたか
bool g_picking = false;       // フォルダを選択する画面を表示しているか
std::function<std::wstring(HWND, const std::wstring&)> g_picker_for_test;

HRESULT CALLBACK notice_proc(HWND hwnd, UINT message, WPARAM, LPARAM, LONG_PTR) {
    if (message == TDN_CREATED) g_notice = hwnd;
    if (message == TDN_DESTROYED) g_notice = nullptr;
    return S_OK;
}

// 案内と聞く画面の、同じ所
TASKDIALOGCONFIG base_config(HWND owner) {
    TASKDIALOGCONFIG config{};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | (IsIconic(owner) ? 0 : TDF_POSITION_RELATIVE_TO_WINDOW);
    config.pszWindowTitle = tr("app.window_title");
    config.pszMainIcon = TD_INFORMATION_ICON;
    config.pfCallback = notice_proc;
    config.cxWidth = NOTICE_WIDTH;
    return config;
}

// 案内を1回表示する。押したボタンを返す(表示できない時は IDCANCEL)
int show_once(HWND owner, BOOL& hide) {
    const std::wstring& dir = g_settings_config.output_dir;
    const char* warning = !can_write_to(dir) ? "notice.unwritable" : is_cloud_synced(dir) ? "notice.synced" : nullptr;
    const std::wstring text = trf("notice.text", { { "folder", dir } });
    const TASKDIALOG_BUTTON buttons[] = { { ID_CHANGE_DIR, tr("notice.change") }, { IDCANCEL, tr("notice.close") } };

    TASKDIALOGCONFIG config = base_config(owner);
    if (hide) config.dwFlags |= TDF_VERIFICATION_FLAG_CHECKED;
    config.pszMainInstruction = tr("notice.title");
    config.pszContent = text.c_str();
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = warning ? ID_CHANGE_DIR : IDCANCEL;
    config.pszVerificationText = tr("notice.hide");
    if (warning) {
        config.pszFooterIcon = TD_WARNING_ICON;
        config.pszFooter = tr(warning);
    }

    int pressed = IDCANCEL;
    return SUCCEEDED(TaskDialogIndirect(&config, &pressed, nullptr, &hide)) ? pressed : IDCANCEL;
}

// 保存先の案内。閉じるまで、保存先を何度でも変更できる
void show_save_notice(HWND owner, const std::function<void()>& on_changed) {
    BOOL hide = FALSE;
    while (show_once(owner, hide) == ID_CHANGE_DIR && IsWindow(owner)) {
        g_picking = true;
        const std::wstring picked = pick_save_dir(owner, g_settings_config.auto_save_default_dir ? std::wstring() : g_settings_config.output_dir);
        g_picking = false;
        if (!IsWindow(owner)) return;
        if (picked.empty()) continue;
        g_settings_config.output_dir = picked;
        g_settings_config.auto_save_default_dir = false;
        save_user_settings();
        if (on_changed) on_changed();
    }
    if (hide && IsWindow(owner)) {
        g_hide_save_notice = true;
        save_user_settings();
    }
}

// PC とゲームの設定の情報を保存してよいかを聞く
void ask_pc_info_question(HWND owner, const std::function<void()>& on_allowed) {
    std::wstring text;
    const auto line = [&text](const wchar_t* words) { text += std::wstring(text.empty() ? L"" : L"\n") + words; };
    for (const char* key : { "consent.purpose", "consent.place", "consent.not_sent" }) line(tr(key));
    line(L"");
    line(tr("consent.saved"));
    for (const char* key : { "consent.saved_parts", "consent.saved_windows", "consent.saved_network", "consent.saved_games" }) line(tr(key));
    line(L"");
    line(tr("consent.not_saved"));
    line(tr("consent.not_saved_names"));
    line(L"");
    line(tr("consent.later"));

    const TASKDIALOG_BUTTON buttons[] = { { ID_SAVE_PC_INFO, tr("consent.yes") }, { IDCANCEL, tr("consent.no") } };
    TASKDIALOGCONFIG config = base_config(owner);
    config.pszMainInstruction = tr("consent.title");
    config.pszContent = text.c_str();
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = ID_SAVE_PC_INFO;

    int pressed = IDCANCEL;
    const bool shown = SUCCEEDED(TaskDialogIndirect(&config, &pressed, nullptr, nullptr));
    if (!shown || g_closed_by_key || !IsWindow(owner)) return; // 答えていないので、次に起動した時に聞く
    g_settings_config.pc_info_consent = pressed == ID_SAVE_PC_INFO ? PcInfoConsent::YES : PcInfoConsent::NO;
    save_user_settings();
    if (pressed == ID_SAVE_PC_INFO && on_allowed) on_allowed();
}

} // namespace

bool save_notice_wanted() {
    return !g_hide_save_notice && !g_settings_config.output_dir.empty();
}

bool pc_info_question_wanted() {
    return g_settings_config.pc_info_consent == PcInfoConsent::NOT_ASKED && !g_settings_config.output_dir.empty();
}

void show_start_notices(HWND owner, const std::function<void()>& on_dir_changed, const std::function<void()>& on_pc_info_allowed) {
    if (g_notice || g_picking) return;
    g_closed_by_key = false;
    if (save_notice_wanted()) show_save_notice(owner, on_dir_changed);
    if (!g_closed_by_key && IsWindow(owner) && pc_info_question_wanted()) ask_pc_info_question(owner, on_pc_info_allowed);
}

bool close_save_notice() {
    if (g_picking) return false;
    if (g_notice) {
        g_closed_by_key = true;
        SendMessageW(g_notice, TDM_CLICK_BUTTON, IDCANCEL, 0);
    }
    return true;
}

void set_save_dir_picker_for_test(std::function<std::wstring(HWND, const std::wstring&)> picker) {
    g_picker_for_test = std::move(picker);
}

std::wstring pick_save_dir(HWND owner, const std::wstring& current) {
    if (g_picker_for_test) return g_picker_for_test(owner, current);

    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dialog)))) return {};
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    dialog->SetTitle(tr("settings.save_dir_pick"));

    std::wstring start = current;
    if (start.empty()) {
        wchar_t windows_dir[MAX_PATH]{};
        const UINT n = GetWindowsDirectoryW(windows_dir, MAX_PATH);
        if (n >= 3 && n < MAX_PATH) start.assign(windows_dir, 3); // 「C:\」
    }
    IShellItem* place = nullptr;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&place)))) {
        dialog->SetFolder(place);
        place->Release();
    }

    std::wstring picked;
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) picked = path;
        CoTaskMemFree(path);
        item->Release();
    }
    dialog->Release();
    return picked;
}

} // namespace stuttometer::gui
