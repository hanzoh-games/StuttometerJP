// 画面を測る道具(test_screens)だけで使う部品。説明は screen_probe.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
// このファイルだけは、SCREEN_PROBE_IMPLEMENTATION を付けて組み立てる(差し替えをしない)。

#include "screen_probe.hpp"

#include <algorithm>
#include <cstring>

namespace probe {

namespace {
std::vector<HWND> g_painting; // 今、描いている窓(入れ子になる事がある)
std::wstring g_app_data;
std::wstring g_documents;
const wchar_t* g_footer = nullptr;

LONG width_of(const RECT& r) { return r.right - r.left; }
LONG height_of(const RECT& r) { return r.bottom - r.top; }
} // namespace

std::vector<DrawnText>& drawn() {
    static std::vector<DrawnText> v;
    return v;
}

std::vector<ImageText>& image_drawn() {
    static std::vector<ImageText> v;
    return v;
}

std::vector<ShownTaskDialog>& task_dialogs() {
    static std::vector<ShownTaskDialog> v;
    return v;
}

std::vector<ShownMessage>& messages() {
    static std::vector<ShownMessage> v;
    return v;
}

int message_box(HWND, LPCWSTR text, LPCWSTR title, UINT type) {
    messages().push_back({ title, text });
    return (type & MB_TYPEMASK) == MB_YESNO ? IDYES : IDOK;
}

std::vector<SentKey>& sent_keys() {
    static std::vector<SentKey> v;
    return v;
}

UINT send_input(UINT count, LPINPUT inputs, int size) {
    if (size != static_cast<int>(sizeof(INPUT))) return 0;
    for (UINT i = 0; i < count; ++i) {
        if (inputs[i].type == INPUT_KEYBOARD) sent_keys().push_back({ inputs[i].ki.wVk, (inputs[i].ki.dwFlags & KEYEVENTF_KEYUP) != 0 });
    }
    return count;
}

std::wstring& copied_text() {
    static std::wstring text;
    return text;
}

HANDLE set_clipboard(UINT format, HANDLE memory) {
    if (format == CF_UNICODETEXT) {
        if (const auto* text = static_cast<const wchar_t*>(GlobalLock(memory))) copied_text() = text;
        GlobalUnlock(memory);
    }
    GlobalFree(memory); // 本物は、渡した物を Windows が受け取る
    return reinterpret_cast<HANDLE>(1);
}

void set_app_data(const std::wstring& dir) { g_app_data = dir; }
void set_documents(const std::wstring& dir) { g_documents = dir; }
void set_footer(const wchar_t* text) { g_footer = text; }

HRESULT task_dialog(const TASKDIALOGCONFIG* config, int* button, int* radio, BOOL* checked) {
    TASKDIALOGCONFIG c = *config;
    if (g_footer) {
        c.pszFooter = g_footer;
        c.pszFooterIcon = TD_WARNING_ICON;
    }
    const auto text = [](PCWSTR s) { return s ? std::wstring(s) : std::wstring(); };
    ShownTaskDialog d{ text(c.pszWindowTitle), text(c.pszMainInstruction), text(c.pszContent), text(c.pszVerificationText), text(c.pszFooter), {},
                       (c.dwFlags & TDF_VERIFICATION_FLAG_CHECKED) != 0 };
    for (UINT i = 0; i < c.cButtons; ++i) d.buttons.push_back(text(c.pButtons[i].pszButtonText));
    task_dialogs().push_back(std::move(d));
    return ::TaskDialogIndirect(&c, button, radio, checked);
}

int draw_text(HDC hdc, LPCWSTR text, int len, LPRECT rc, UINT format) {
    if (!(format & DT_CALCRECT) && text && rc) {
        DrawnText d;
        // 窓に直接描く時は、その窓。いったん別の場所に描いてから写す時は、描いている途中の窓。
        d.hwnd = WindowFromDC(hdc);
        if (!d.hwnd && !g_painting.empty()) d.hwnd = g_painting.back();
        d.text = len < 0 ? std::wstring(text) : std::wstring(text, static_cast<size_t>(len));
        d.box = *rc;
        d.format = format;

        const UINT drop = DT_END_ELLIPSIS | DT_PATH_ELLIPSIS | DT_WORD_ELLIPSIS | DT_VCENTER | DT_BOTTOM | DT_CENTER | DT_RIGHT;
        RECT need{};
        if (format & DT_WORDBREAK) need.right = width_of(*rc);
        ::DrawTextW(hdc, text, len, &need, (format & ~drop) | DT_CALCRECT);
        d.need_w = width_of(need);
        d.need_h = height_of(need);

        d.ink = { rc->left, rc->top, rc->left + d.need_w, rc->top + d.need_h };
        LONG dx = 0, dy = 0;
        if (format & DT_CENTER) dx = (width_of(*rc) - d.need_w) / 2;
        else if (format & DT_RIGHT) dx = width_of(*rc) - d.need_w;
        if (format & DT_VCENTER) dy = (height_of(*rc) - d.need_h) / 2;
        else if (format & DT_BOTTOM) dy = height_of(*rc) - d.need_h;
        OffsetRect(&d.ink, dx, dy);
        drawn().push_back(std::move(d));
    }
    return ::DrawTextW(hdc, text, len, rc, format);
}

HDC begin_paint(HWND hwnd, LPPAINTSTRUCT ps) {
    g_painting.push_back(hwnd);
    return ::BeginPaint(hwnd, ps);
}

BOOL end_paint(HWND hwnd, const PAINTSTRUCT* ps) {
    const auto it = std::find(g_painting.rbegin(), g_painting.rend(), hwnd);
    if (it != g_painting.rend()) g_painting.erase(std::next(it).base());
    return ::EndPaint(hwnd, ps);
}

void image_text(const Gdiplus::Graphics& g, const WCHAR* text, INT len, const Gdiplus::Font* font,
                const Gdiplus::RectF& box, const Gdiplus::StringFormat* format) {
    using namespace Gdiplus;
    ImageText t;
    t.text = len < 0 ? std::wstring(text) : std::wstring(text, static_cast<size_t>(len));
    t.box = box;
    INT chars = 0, lines = 0;
    g.MeasureString(text, len, font, box, format, &t.ink, &chars, &lines);
    t.fitted = chars;
    if (format && (format->GetFormatFlags() & StringFormatFlagsNoWrap)) {
        RectF free_size;
        g.MeasureString(text, len, font, PointF(0.0f, 0.0f), format, &free_size);
        t.need_w = free_size.Width;
    }
    image_drawn().push_back(std::move(t));
}

HRESULT known_folder(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* out) {
    if (id != FOLDERID_LocalAppData && id != FOLDERID_Documents) return ::SHGetKnownFolderPath(id, flags, token, out);
    const std::wstring& dir = id == FOLDERID_Documents ? g_documents : g_app_data;
    const size_t bytes = (dir.size() + 1) * sizeof(wchar_t);
    *out = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
    if (!*out) return E_OUTOFMEMORY;
    std::memcpy(*out, dir.c_str(), bytes);
    return S_OK;
}

HRESULT folder_path(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR out) {
    if (csidl != CSIDL_LOCAL_APPDATA) return ::SHGetFolderPathW(hwnd, csidl, token, flags, out);
    return wcscpy_s(out, MAX_PATH, g_app_data.c_str()) == 0 ? S_OK : E_FAIL;
}

} // namespace probe
