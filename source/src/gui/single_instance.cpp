// アプリを1つだけ起動する。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "single_instance.hpp"

#include <cwchar>

namespace stuttometer::gui {

namespace {

constexpr LRESULT SHOWN = 1;
constexpr DWORD RETRY_MS = 100;  // 先に起動した方が答えない時に、次に試すまでの時間
constexpr UINT REPLY_MS = 1'000; // 1回の答えを待つ時間

// 目印の名前。場所をそのまま使うと、名前の長さの制限を超える事があるので、短い番号に変える(FNV-1a)
std::wstring mark_name(std::wstring settings_file) {
    CharLowerBuffW(settings_file.data(), static_cast<DWORD>(settings_file.size()));
    unsigned long long number = 14695981039346656037ULL;
    for (const wchar_t c : settings_file) {
        number = (number ^ static_cast<unsigned long long>(c)) * 1099511628211ULL;
    }
    wchar_t name[64]{};
    swprintf_s(name, L"Local\\StuttometerJP_%016llx", number);
    return name;
}

struct Search {
    const wchar_t* window_class;
    bool shown;
};

BOOL CALLBACK ask_window(HWND hwnd, LPARAM param) noexcept {
    auto& search = *reinterpret_cast<Search*>(param);
    wchar_t name[64]{};
    if (GetClassNameW(hwnd, name, 64) == 0 || std::wcscmp(name, search.window_class) != 0) return TRUE;

    DWORD process_id = 0;
    GetWindowThreadProcessId(hwnd, &process_id);
    AllowSetForegroundWindow(process_id); // 利用者が今起動した、こちらのアプリの代わりに、手前に表示してよい事にする

    // 元の Stuttometer の画面も同じ種類の名前だが、この知らせを知らないので 0 を返す
    DWORD_PTR reply = 0;
    if (SendMessageTimeoutW(hwnd, show_in_front_message(), 0, 0, SMTO_ABORTIFHUNG, REPLY_MS, &reply) != 0 &&
        reply == static_cast<DWORD_PTR>(SHOWN)) {
        search.shown = true;
    }
    return search.shown ? FALSE : TRUE;
}

struct Usable {
    HWND main_window;
    HWND found;
};

BOOL CALLBACK find_usable(HWND hwnd, LPARAM param) noexcept {
    auto& usable = *reinterpret_cast<Usable*>(param);
    if (!IsWindowVisible(hwnd) || !IsWindowEnabled(hwnd) || GetAncestor(hwnd, GA_ROOTOWNER) != usable.main_window) return TRUE;
    if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0) return TRUE; // 説明の吹き出しや通知
    usable.found = hwnd;
    return FALSE;
}

// 利用者が今操作できる画面。設定などの小さな画面を開いている間は、その画面(そこからさらに開いた画面があれば、その画面)
HWND usable_window(HWND main_window) noexcept {
    Usable usable{ main_window, nullptr };
    EnumThreadWindows(GetWindowThreadProcessId(main_window, nullptr), find_usable, reinterpret_cast<LPARAM>(&usable));
    return usable.found ? usable.found : main_window;
}

bool ask_first_one(const wchar_t* window_class) noexcept {
    Search search{ window_class, false };
    EnumWindows(ask_window, reinterpret_cast<LPARAM>(&search));
    return search.shown;
}

} // namespace

SingleInstance::SingleInstance(const std::wstring& settings_file, const wchar_t* window_class, DWORD wait_ms) {
    mark_ = CreateMutexW(nullptr, FALSE, mark_name(settings_file).c_str());
    if (!mark_) return; // 目印を作れない時も、起動はできるようにする

    const ULONGLONG until = GetTickCount64() + wait_ms;
    for (DWORD wait = 0;; wait = RETRY_MS) {
        // 先に起動した方が終わっていれば、目印を受け取れる
        const DWORD result = WaitForSingleObject(mark_, wait);
        if (result == WAIT_OBJECT_0 || result == WAIT_ABANDONED) return;
        if (ask_first_one(window_class)) {
            started_as_ = StartedAs::SECOND;
            return;
        }
        if (result == WAIT_FAILED || GetTickCount64() >= until) {
            started_as_ = StartedAs::NO_REPLY;
            return;
        }
    }
}

SingleInstance::~SingleInstance() {
    if (!mark_) return;
    if (started_as_ == StartedAs::FIRST) ReleaseMutex(mark_);
    CloseHandle(mark_);
}

UINT show_in_front_message() noexcept {
    static const UINT message = RegisterWindowMessageW(L"StuttometerJP.ShowInFront");
    return message;
}

LRESULT show_in_front(HWND main_window) noexcept {
    if (!IsWindowVisible(main_window)) return 0; // 最小化している時は、表示している物として扱われる
    if (IsIconic(main_window)) ShowWindow(main_window, SW_RESTORE);
    SetForegroundWindow(usable_window(main_window));
    return SHOWN;
}

} // namespace stuttometer::gui
