// 説明は print_screen.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "print_screen.hpp"

#include "stuttometer/privilege_utils.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <string>
#include <utility>

namespace stuttometer::gui {

namespace {

constexpr int MODIFIER_KEYS[] = { VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN };
constexpr DWORD MODIFIER_GRACE_MS = 250; // Alt + PrintScreen などで、Alt を少し先に離した時も、一緒に押したとみなす時間
constexpr ULONGLONG COPY_MS = 2000;      // コピーされてから、PrintScreen を離すまでの時間(押し続けると、コピーがくり返される)

HHOOK g_hook = nullptr;
PrintScreenPc g_test_pc;
DWORD g_clipboard_number = 0;
std::optional<ULONGLONG> g_clipboard_changed; // クリップボードの中身が変わった事に気付いた時刻
std::optional<DWORD> g_modifier_released;     // 最後に Ctrl・Alt・Shift・Windows キーを離した時刻

DWORD clipboard_number() { return g_test_pc.clipboard_number ? g_test_pc.clipboard_number() : GetClipboardSequenceNumber(); }

// コピーは、このスレッドが押した時の知らせを受け取る時に、Windows が行う。次に受け取る知らせで、番号が変わった事が分かる
void look_at_clipboard() {
    const DWORD number = clipboard_number();
    if (std::exchange(g_clipboard_number, number) != number) g_clipboard_changed = GetTickCount64();
}

bool copied_just_now() noexcept {
    const auto changed = std::exchange(g_clipboard_changed, std::nullopt);
    return changed && GetTickCount64() - *changed < COPY_MS;
}

// Alt + PrintScreen・Windows + PrintScreen などは、Windows の別の働きになる
bool pressed_with_modifier(DWORD now) noexcept {
    if (std::any_of(std::begin(MODIFIER_KEYS), std::end(MODIFIER_KEYS), [](int key) { return GetKeyState(key) < 0; })) return true;
    return g_modifier_released && now - *g_modifier_released < MODIFIER_GRACE_MS;
}

DWORD windows_build() {
    const std::string name = get_os_build_string(); // 例: "Windows 10.0.26200"
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? 0 : std::strtoul(name.c_str() + dot + 1, nullptr, 10);
}

// 設定 → アクセシビリティ → キーボード の、PrintScreen の設定。変更した事が無い PC では、値が無い
bool setting_on() {
    if (g_test_pc.setting_on) return g_test_pc.setting_on();
    DWORD value = 0;
    DWORD size = sizeof(value);
    const LSTATUS rc = RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Keyboard", L"PrintScreenKeyForSnippingEnabled",
                                    RRF_RT_REG_DWORD, nullptr, &value, &size);
    return print_screen_setting_on(rc == ERROR_SUCCESS ? std::optional<DWORD>(value) : std::nullopt, windows_build());
}

// Windows + Shift + S を押して離す
void send_snipping_shortcut() noexcept {
    const auto key = [](WORD vk, DWORD flags) noexcept {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = vk;
        input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        input.ki.dwFlags = flags;
        return input;
    };
    INPUT keys[] = {
        key(VK_LWIN, KEYEVENTF_EXTENDEDKEY),
        key(VK_LSHIFT, 0),
        key('S', 0),
        key('S', KEYEVENTF_KEYUP),
        key(VK_LSHIFT, KEYEVENTF_KEYUP),
        key(VK_LWIN, KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP),
    };
    SendInput(static_cast<UINT>(std::size(keys)), keys, static_cast<int>(sizeof(INPUT)));
}

void on_key_released(WPARAM key, DWORD time) {
    if (std::find(std::begin(MODIFIER_KEYS), std::end(MODIFIER_KEYS), static_cast<int>(key)) != std::end(MODIFIER_KEYS)) {
        g_modifier_released = time;
        return;
    }
    if (key == VK_SNAPSHOT && copied_just_now() && !pressed_with_modifier(time) && setting_on()) send_snipping_shortcut();
}

// PrintScreen は、押した時の知らせが届かない(Windows が使う)。離した時の知らせだけを見る
LRESULT CALLBACK message_hook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && (wParam & PM_REMOVE) != 0) {
        look_at_clipboard();
        const MSG& msg = *reinterpret_cast<const MSG*>(lParam);
        if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) on_key_released(msg.wParam, msg.time);
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

} // namespace

void watch_print_screen() noexcept {
    if (g_hook) return;
    g_clipboard_number = clipboard_number();
    g_hook = SetWindowsHookExW(WH_GETMESSAGE, message_hook, nullptr, GetCurrentThreadId());
}

void unwatch_print_screen() noexcept {
    if (g_hook) UnhookWindowsHookEx(std::exchange(g_hook, nullptr));
}

void set_print_screen_pc_for_test(PrintScreenPc pc) {
    g_test_pc = std::move(pc);
    g_clipboard_number = clipboard_number();
    g_clipboard_changed.reset();
}

} // namespace stuttometer::gui
