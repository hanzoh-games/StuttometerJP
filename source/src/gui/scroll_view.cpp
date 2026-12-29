// 縦と横のスクロール。説明は scroll_view.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "scroll_view.hpp"

#include <algorithm>
#include <climits>
#include <map>

namespace stuttometer::gui {

namespace {

struct View {
    int content_w{0};
    int content_h{0};
    int x{0};
    int y{0};
    int wheel{0};
    int hwheel{0};
    bool busy{false};
};

// 画面の処理だけで使うので、鍵は要らない
std::map<HWND, View>& views() {
    static std::map<HWND, View> v;
    return v;
}

RECT g_test_work_area{};

int bar_size(int metric, UINT dpi) noexcept {
    return GetSystemMetricsForDpi(metric, dpi ? dpi : 96);
}

void apply_bar(HWND hwnd, int bar, bool needed, int content, int view, int& pos) noexcept {
    pos = needed ? std::clamp(pos, 0, std::max(0, content - view)) : 0;
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = needed ? content - 1 : 0;
    si.nPage = static_cast<UINT>(needed ? view : 1);
    si.nPos = pos;
    SetScrollInfo(hwnd, bar, &si, TRUE);
    const DWORD style = static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE));
    const bool shown = (style & (bar == SB_VERT ? WS_VSCROLL : WS_HSCROLL)) != 0;
    if (shown != needed) ShowScrollBar(hwnd, bar, needed ? TRUE : FALSE);
}

SIZE view_size(HWND hwnd) noexcept {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    return { rc.right, rc.bottom };
}

void scroll_to(HWND hwnd, View& v, int x, int y) noexcept {
    const SIZE view = view_size(hwnd);
    x = std::clamp(x, 0, std::max(0, v.content_w - static_cast<int>(view.cx)));
    y = std::clamp(y, 0, std::max(0, v.content_h - static_cast<int>(view.cy)));
    const int dx = v.x - x;
    const int dy = v.y - y;
    if (dx == 0 && dy == 0) return;
    v.x = x;
    v.y = y;
    SetScrollPos(hwnd, SB_HORZ, x, TRUE);
    SetScrollPos(hwnd, SB_VERT, y, TRUE);
    ScrollWindowEx(hwnd, dx, dy, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE);
    InvalidateRect(hwnd, nullptr, FALSE);
    UpdateWindow(hwnd);
}

int line_step(HWND hwnd) noexcept {
    const UINT dpi = GetDpiForWindow(hwnd);
    return MulDiv(40, static_cast<int>(dpi ? dpi : 96), 96);
}

int position_from_bar(HWND hwnd, int bar, WORD code, int pos, int view) noexcept {
    switch (code) {
        case SB_LINEUP:   return pos - line_step(hwnd);
        case SB_LINEDOWN: return pos + line_step(hwnd);
        case SB_PAGEUP:   return pos - std::max(1, view - line_step(hwnd));
        case SB_PAGEDOWN: return pos + std::max(1, view - line_step(hwnd));
        case SB_TOP:      return 0;
        case SB_BOTTOM:   return INT_MAX / 2;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: {
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_TRACKPOS;
            return GetScrollInfo(hwnd, bar, &si) ? si.nTrackPos : pos;
        }
        default: return pos;
    }
}

} // namespace

SIZE fit_window_size(int content_w, int content_h, DWORD style, DWORD ex_style, UINT dpi, const RECT& work_area) noexcept {
    if (dpi == 0) dpi = 96;
    RECT rc = { 0, 0, content_w, content_h };
    AdjustWindowRectExForDpi(&rc, style & ~static_cast<DWORD>(WS_VSCROLL | WS_HSCROLL), FALSE, ex_style, dpi);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    const int work_w = work_area.right - work_area.left;
    const int work_h = work_area.bottom - work_area.top;
    if (work_w <= 0 || work_h <= 0) return { w, h };

    const int bar_w = bar_size(SM_CXVSCROLL, dpi);
    const int bar_h = bar_size(SM_CYHSCROLL, dpi);
    bool need_h = w > work_w;
    const bool need_v = h > work_h || (need_h && h + bar_h > work_h);
    if (need_v && w + bar_w > work_w) need_h = true;
    if (need_v) w += bar_w;
    if (need_h) h += bar_h;
    return { std::min(w, work_w), std::min(h, work_h) };
}

RECT work_area_of(HWND hwnd) noexcept {
    if (g_test_work_area.right > g_test_work_area.left) return g_test_work_area;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    const HMONITOR monitor = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
    if (monitor && GetMonitorInfoW(monitor, &mi)) return mi.rcWork;
    RECT rc{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &rc, 0);
    return rc;
}

void scroll_view_set_content(HWND hwnd, int content_w, int content_h) noexcept {
    if (!hwnd || IsIconic(hwnd)) return;
    View& v = views()[hwnd];
    if (v.busy) return; // 棒を付け外しすると WM_SIZE がもう一度来る
    v.busy = true;
    v.content_w = content_w;
    v.content_h = content_h;

    const UINT dpi = GetDpiForWindow(hwnd);
    const DWORD style = static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE));
    const int bar_w = bar_size(SM_CXVSCROLL, dpi);
    const int bar_h = bar_size(SM_CYHSCROLL, dpi);
    const SIZE now = view_size(hwnd);
    const int full_w = now.cx + ((style & WS_VSCROLL) ? bar_w : 0);
    const int full_h = now.cy + ((style & WS_HSCROLL) ? bar_h : 0);
    bool need_h = content_w > full_w;
    const bool need_v = content_h > full_h || (need_h && content_h > full_h - bar_h);
    if (need_v && content_w > full_w - bar_w) need_h = true;

    apply_bar(hwnd, SB_VERT, need_v, content_h, full_h - (need_h ? bar_h : 0), v.y);
    apply_bar(hwnd, SB_HORZ, need_h, content_w, full_w - (need_v ? bar_w : 0), v.x);
    v.busy = false;
}

ScrollState scroll_view_state(HWND hwnd) noexcept {
    const SIZE view = hwnd ? view_size(hwnd) : SIZE{};
    ScrollState s{ view.cx, view.cy, 0, 0 };
    const auto it = views().find(hwnd);
    if (it != views().end()) {
        s.width = std::max(s.width, it->second.content_w);
        s.height = std::max(s.height, it->second.content_h);
        s.x = it->second.x;
        s.y = it->second.y;
    }
    return s;
}

bool scroll_view_on_message(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
    const auto it = views().find(hwnd);
    if (it == views().end()) return false;
    View& v = it->second;
    const SIZE view = view_size(hwnd);
    switch (msg) {
        case WM_VSCROLL:
            if (lParam != 0) return false; // 部品の側の棒
            scroll_to(hwnd, v, v.x, position_from_bar(hwnd, SB_VERT, LOWORD(wParam), v.y, view.cy));
            return true;
        case WM_HSCROLL:
            if (lParam != 0) return false;
            scroll_to(hwnd, v, position_from_bar(hwnd, SB_HORZ, LOWORD(wParam), v.x, view.cx), v.y);
            return true;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            const bool sideways = msg == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0;
            if (sideways ? v.content_w <= view.cx : v.content_h <= view.cy) return false;
            int& rest = sideways ? v.hwheel : v.wheel;
            rest += GET_WHEEL_DELTA_WPARAM(wParam) * (msg == WM_MOUSEHWHEEL ? -1 : 1);
            const int notches = rest / WHEEL_DELTA;
            rest -= notches * WHEEL_DELTA;
            const int step = notches * line_step(hwnd) * 2;
            if (sideways) scroll_to(hwnd, v, v.x - step, v.y);
            else scroll_to(hwnd, v, v.x, v.y - step);
            return true;
        }
        default:
            return false;
    }
}

void scroll_view_reveal(HWND root, HWND child) noexcept {
    if (!child || !IsChild(root, child)) return;
    // 部品を入れている窓のうち、一番近い、スクロールできる窓を動かす
    HWND hwnd = child;
    auto it = views().end();
    while (hwnd != root && it == views().end()) {
        hwnd = GetAncestor(hwnd, GA_PARENT);
        if (!hwnd) return;
        it = views().find(hwnd);
    }
    if (it == views().end()) return;
    View& v = it->second;
    const SIZE view = view_size(hwnd);
    if (v.content_w <= view.cx && v.content_h <= view.cy) return;
    RECT rc{};
    GetWindowRect(child, &rc);
    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&rc), 2);
    const int pad = line_step(hwnd) / 4;
    int x = v.x, y = v.y;
    if (rc.right + pad > view.cx) x += rc.right + pad - view.cx;
    if (rc.bottom + pad > view.cy) y += rc.bottom + pad - view.cy;
    // 窓より大きい部品は、左上を見せる
    if (rc.left - pad < x - v.x) x = v.x + rc.left - pad;
    if (rc.top - pad < y - v.y) y = v.y + rc.top - pad;
    scroll_to(hwnd, v, x, y);
}

void place_child(HWND parent, HWND child, int x, int y, int w, int h) noexcept {
    if (!child) return;
    const ScrollState s = scroll_view_state(parent);
    MoveWindow(child, x - s.x, y - s.y, w, h, TRUE);
}

void scroll_view_forget(HWND hwnd) noexcept { views().erase(hwnd); }

void set_work_area_for_test(const RECT& rc) noexcept { g_test_work_area = rc; }

} // namespace stuttometer::gui
