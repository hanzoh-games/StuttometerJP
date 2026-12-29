#pragma once

// 画面を測る道具(test_screens)だけで使う部品。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 画面のプログラムの全部のファイルの先頭に読み込ませて(/FI)、次の2つをする。
// - 文を描く命令を差し替えて、描いた文・枠の大きさ・文が実際に占める大きさを記録する。
// - PC の設定に触る命令(ショートカットキーの登録・音・設定と記録の保存場所)を、何もしない物か、検査用の場所に差し替える。
// - ほかの画面にキーを送る命令を差し替えて、送ったキーを記録する(実際には送らない)。
// - クリップボードにコピーする命令を差し替えて、コピーした文を記録する(本物のクリップボードには触らない)。
// - Windows 標準の小さな画面(TaskDialog)に渡した文を記録する(画面は本物を表示する)。
// - 知らせの窓(MessageBox)を開く命令を差し替えて、文を記録する(窓は開かずに、「OK」を押した事にする)。

#include <windows.h>
#include <commctrl.h>
#include <objidl.h>
#include <mmsystem.h>
#include <shlobj.h>
#include <gdiplus.h>

#include <string>
#include <vector>

namespace probe {

// 画面に描いた文
struct DrawnText {
    HWND hwnd{nullptr};     // 描いた窓
    std::wstring text;
    RECT box{};             // プログラムが決めた枠
    RECT ink{};             // 文が実際に占める範囲
    int need_w{0};          // 全部を表示するのに要る幅
    int need_h{0};
    UINT format{0};
};

// 画像に描いた文
struct ImageText {
    std::wstring text;
    Gdiplus::RectF box;     // プログラムが決めた枠
    Gdiplus::RectF ink;     // 文が実際に占める範囲
    float need_w{0.0f};     // 全部を表示するのに要る幅(折り返す文は 0)
    int fitted{0};          // 枠に入った文字の数
};

// Windows 標準の小さな画面(TaskDialog)に渡した物
struct ShownTaskDialog {
    std::wstring title, instruction, content, check_box, footer;
    std::vector<std::wstring> buttons;
    bool checked{false};    // 初めからチェックマークが入っているか
};

// 知らせの窓(MessageBox)に渡した物
struct ShownMessage {
    std::wstring title, text;
};

// ほかの画面に送ったキー
struct SentKey {
    WORD key{0};
    bool released{false};   // 離したか(false = 押した)
    bool operator==(const SentKey&) const = default;
};

std::vector<DrawnText>& drawn();
std::vector<ImageText>& image_drawn();
std::vector<ShownTaskDialog>& task_dialogs(); // 表示した順
std::vector<ShownMessage>& messages();        // 表示した順
std::vector<SentKey>& sent_keys();
std::wstring& copied_text();                 // 最後にコピーした文
void set_app_data(const std::wstring& dir);
void set_documents(const std::wstring& dir);
void set_footer(const wchar_t* text);         // 写しを撮るために、次から下に表示する文を変える(nullptr = 変えない)

int draw_text(HDC hdc, LPCWSTR text, int len, LPRECT rc, UINT format);
HDC begin_paint(HWND hwnd, LPPAINTSTRUCT ps);
BOOL end_paint(HWND hwnd, const PAINTSTRUCT* ps);
void image_text(const Gdiplus::Graphics& g, const WCHAR* text, INT len, const Gdiplus::Font* font,
                const Gdiplus::RectF& box, const Gdiplus::StringFormat* format);
HRESULT task_dialog(const TASKDIALOGCONFIG* config, int* button, int* radio, BOOL* checked);
int message_box(HWND owner, LPCWSTR text, LPCWSTR title, UINT type);
UINT send_input(UINT count, LPINPUT inputs, int size);
HANDLE set_clipboard(UINT format, HANDLE memory);
HRESULT known_folder(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* out);
HRESULT folder_path(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR out);

template <class... Args>
inline BOOL nothing(Args&&...) noexcept { return TRUE; }

} // namespace probe

namespace Gdiplus {
class ProbeGraphics : public Graphics {
public:
    explicit ProbeGraphics(Image* image) : Graphics(image) {}
    Status DrawString(const WCHAR* text, INT len, const Font* font, const RectF& box, const StringFormat* format, const Brush* brush) {
        ::probe::image_text(*this, text, len, font, box, format);
        return Graphics::DrawString(text, len, font, box, format, brush);
    }
};
} // namespace Gdiplus

#ifndef SCREEN_PROBE_IMPLEMENTATION
#undef DrawTextW
#undef PlaySoundW
#undef MessageBoxW
#define DrawTextW(...) ::probe::draw_text(__VA_ARGS__)
#define BeginPaint(...) ::probe::begin_paint(__VA_ARGS__)
#define EndPaint(...) ::probe::end_paint(__VA_ARGS__)
#define RegisterHotKey(...) ::probe::nothing(__VA_ARGS__)
#define UnregisterHotKey(...) ::probe::nothing(__VA_ARGS__)
#define PlaySoundW(...) ::probe::nothing(__VA_ARGS__)
#define MessageBoxW(...) ::probe::message_box(__VA_ARGS__)
#define SendInput(...) ::probe::send_input(__VA_ARGS__)
#define OpenClipboard(...) ::probe::nothing(__VA_ARGS__)
#define EmptyClipboard(...) ::probe::nothing(__VA_ARGS__)
#define CloseClipboard(...) ::probe::nothing(__VA_ARGS__)
#define SetClipboardData(...) ::probe::set_clipboard(__VA_ARGS__)
#define TaskDialogIndirect(...) ::probe::task_dialog(__VA_ARGS__)
#define SHGetKnownFolderPath(...) ::probe::known_folder(__VA_ARGS__)
#define SHGetFolderPathW(...) ::probe::folder_path(__VA_ARGS__)
#define Graphics ProbeGraphics
#endif
