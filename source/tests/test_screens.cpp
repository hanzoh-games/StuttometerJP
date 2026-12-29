// 画面を測る道具。全部の画面を実際に描かせて、文字のはみ出し・重なりを数字で調べ、写しを PNG に残す。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 使い方: test_screens.exe <結果を入れるフォルダ> [--picker]
// - --picker を付けると、保存先のフォルダを選択する画面(Windows の物)だけを実際に開いて、写しを撮る。
// - 窓を開くので、tools\quiet_run を使って、見えない画面の上で動かす。
// - 記録(ETW)は始めない。音・ショートカットキーの登録・ほかの画面へのキーの送信・本物の設定の保存場所は使わない(screen_probe.hpp)。
// - 結果は <フォルダ>\result.txt。問題が1つも無ければ、終わりの番号は 0。

#define wWinMain stuttometer_gui_entry
#include "../src/gui/main_gui.cpp"
#undef wWinMain

#include "scenario_reports.hpp"
#include "stuttometer/ai_text.hpp"
#include "stuttometer/pc_info.hpp"
#include "stuttometer/session_bundle.hpp"

#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <thread>


namespace stuttometer::gui {

namespace {

FILE* g_out = nullptr;
std::filesystem::path g_dir;
int g_problems = 0;
std::wstring g_part; // 動かす部分(空なら全部)
int g_checked_texts = 0;
int g_checked_controls = 0;
std::set<std::wstring> g_reported; // 同じ問題を何度も書かない

void say(const std::wstring& line) {
    const std::string bytes = utf16_to_utf8(line) + "\n";
    std::fwrite(bytes.data(), 1, bytes.size(), g_out);
    std::fflush(g_out);
}

void problem(const std::wstring& scene, const std::wstring& kind, const std::wstring& what) {
    ++g_problems;
    if (!g_reported.insert(kind + what).second) return;
    say(L"  [" + kind + L"] (" + scene + L") " + what);
}

std::wstring shorten(std::wstring s) {
    for (auto& c : s) if (c == L'\n' || c == L'\r' || c == L'\t') c = L' ';
    if (s.size() > 70) s = s.substr(0, 70) + L"…";
    return L"「" + s + L"」";
}

std::wstring rect_text(const RECT& r) {
    return L"(" + std::to_wstring(r.left) + L"," + std::to_wstring(r.top) + L")-(" + std::to_wstring(r.right) + L"," + std::to_wstring(r.bottom) + L")";
}

std::wstring window_text(HWND hwnd) {
    std::wstring s(static_cast<size_t>(GetWindowTextLengthW(hwnd)) + 1, L'\0');
    s.resize(static_cast<size_t>(GetWindowTextW(hwnd, s.data(), static_cast<int>(s.size()))));
    return s;
}

std::wstring class_of(HWND hwnd) {
    wchar_t buf[128]{};
    GetClassNameW(hwnd, buf, 128);
    return buf;
}

std::wstring name_of(HWND hwnd) {
    std::wstring s = class_of(hwnd) + L" #" + std::to_wstring(GetDlgCtrlID(hwnd));
    const std::wstring t = window_text(hwnd);
    if (!t.empty()) s += L" " + shorten(t);
    return s;
}

void pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

// ---------------------------------------------------------------------------------------------
// 画面の写し
// ---------------------------------------------------------------------------------------------

bool png_encoder(CLSID* clsid) {
    UINT count = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&count, &size);
    std::vector<BYTE> bytes(size);
    auto* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(bytes.data());
    Gdiplus::GetImageEncoders(count, size, info);
    for (UINT i = 0; i < count; ++i) {
        if (std::wstring_view(info[i].MimeType) == L"image/png") {
            *clsid = info[i].Clsid;
            return true;
        }
    }
    return false;
}

void save_window(HWND hwnd, const std::wstring& name, UINT flags = 0) {
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    const HGDIOBJ old = SelectObject(mem, bmp);
    const BOOL ok = PrintWindow(hwnd, mem, flags);
    SelectObject(mem, old);
    CLSID png{};
    if (ok && png_encoder(&png)) {
        Gdiplus::Bitmap image(bmp, nullptr);
        const auto path = g_dir / (name + L".png");
        if (image.Save(path.c_str(), &png, nullptr) != Gdiplus::Ok) say(L"  写しを保存できません: " + path.native());
    } else {
        say(L"  写しを作れません: " + name);
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

// ---------------------------------------------------------------------------------------------
// 測る所
// ---------------------------------------------------------------------------------------------

struct Extent { int w{0}; int h{0}; };

Extent measure_text(HWND hwnd, const std::wstring& text, UINT format, int wrap_w = 0) {
    HDC hdc = GetDC(hwnd);
    const HGDIOBJ font = reinterpret_cast<HGDIOBJ>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    const HGDIOBJ old = font ? SelectObject(hdc, font) : nullptr;
    RECT rc{ 0, 0, wrap_w, 0 };
    DrawTextW(hdc, text.c_str(), -1, &rc, format | DT_CALCRECT | DT_NOPREFIX);
    if (old) SelectObject(hdc, old);
    ReleaseDC(hwnd, hdc);
    return { rc.right - rc.left, rc.bottom - rc.top };
}

// 部品が、親の窓の中身のどこにあるか(スクロールで動かした分を戻す)
RECT place_of(HWND child, HWND parent) {
    RECT rc{};
    GetWindowRect(child, &rc);
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&rc), 2);
    const ScrollState view = scroll_view_state(parent);
    OffsetRect(&rc, view.x, view.y);
    return rc;
}

std::vector<HWND> visible_children(HWND parent) {
    std::vector<HWND> out;
    for (HWND c = GetWindow(parent, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (IsWindowVisible(c)) out.push_back(c);
    }
    return out;
}

bool hits(const RECT& a, const RECT& b, int margin_x, int margin_y) {
    RECT r{};
    return IntersectRect(&r, &a, &b) && (r.right - r.left) > margin_x && (r.bottom - r.top) > margin_y;
}

void check_static(const std::wstring& scene, HWND hwnd) {
    const std::wstring text = window_text(hwnd);
    if (text.empty()) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const bool one_line = (style & SS_CENTERIMAGE) != 0 || (style & SS_TYPEMASK) == SS_LEFTNOWORDWRAP;
    const Extent need = one_line ? measure_text(hwnd, text, DT_SINGLELINE) : measure_text(hwnd, text, DT_WORDBREAK, rc.right);
    if (need.w > rc.right || need.h > rc.bottom) {
        problem(scene, L"はみ出し", name_of(hwnd) + L" 枠 " + std::to_wstring(rc.right) + L"x" + std::to_wstring(rc.bottom) +
                L"、文 " + std::to_wstring(need.w) + L"x" + std::to_wstring(need.h));
    }
}

void check_combo(const std::wstring& scene, HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const UINT dpi = GetDpiForWindow(hwnd);
    const int box_w = rc.right - scale_px(8, dpi) - scale_px(24, dpi); // dark_controls.cpp で描く枠
    const LRESULT count = SendMessageW(hwnd, CB_GETCOUNT, 0, 0);
    COMBOBOXINFO info{ sizeof(COMBOBOXINFO) };
    GetComboBoxInfo(hwnd, &info);
    const LRESULT dropped_w = SendMessageW(hwnd, CB_GETDROPPEDWIDTH, 0, 0);
    const LRESULT item_h = SendMessageW(hwnd, CB_GETITEMHEIGHT, 0, 0);
    for (LRESULT i = 0; i < count; ++i) {
        std::wstring text(static_cast<size_t>(SendMessageW(hwnd, CB_GETLBTEXTLEN, static_cast<WPARAM>(i), 0)) + 1, L'\0');
        SendMessageW(hwnd, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(text.data()));
        text.resize(wcslen(text.c_str()));
        const Extent need = measure_text(hwnd, text, DT_SINGLELINE);
        ++g_checked_controls;
        if (need.w > box_w) {
            problem(scene, L"はみ出し(選択の欄)", L"#" + std::to_wstring(GetDlgCtrlID(hwnd)) + L" " + shorten(text) +
                    L" 枠 " + std::to_wstring(box_w) + L"、文 " + std::to_wstring(need.w));
        }
        if (need.h > item_h) {
            problem(scene, L"はみ出し(一覧の行の高さ)", L"#" + std::to_wstring(GetDlgCtrlID(hwnd)) + L" 行 " + std::to_wstring(item_h) + L"、文 " + std::to_wstring(need.h));
        }
        // 開いた一覧は、右に棒が付く事がある
        const int list_w = static_cast<int>(dropped_w) - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) - 6;
        if (need.w > list_w && need.w > box_w) {
            problem(scene, L"はみ出し(開いた一覧)", L"#" + std::to_wstring(GetDlgCtrlID(hwnd)) + L" " + shorten(text) +
                    L" 枠 " + std::to_wstring(list_w) + L"、文 " + std::to_wstring(need.w));
        }
    }
}

void check_list(const std::wstring& scene, HWND hwnd) {
    const int columns = Header_GetItemCount(ListView_GetHeader(hwnd));
    if (ListView_GetItemCount(hwnd) == 0) return;
    std::vector<int> width, need;
    for (int i = 0; i < columns; ++i) width.push_back(ListView_GetColumnWidth(hwnd, i));
    SendMessageW(hwnd, WM_SETREDRAW, FALSE, 0);
    for (int i = 0; i < columns; ++i) {
        ListView_SetColumnWidth(hwnd, i, LVSCW_AUTOSIZE); // 中の文が全部入る幅
        need.push_back(ListView_GetColumnWidth(hwnd, i));
    }
    for (int i = 0; i < columns; ++i) ListView_SetColumnWidth(hwnd, i, width[static_cast<size_t>(i)]);
    SendMessageW(hwnd, WM_SETREDRAW, TRUE, 0);
    for (int i = 0; i < columns; ++i) {
        const auto n = static_cast<size_t>(i);
        ++g_checked_controls;
        if (need[n] <= width[n]) continue;
        // 一番長い文を探して書く
        std::wstring longest;
        int longest_w = 0;
        for (int row = 0; row < ListView_GetItemCount(hwnd); ++row) {
            wchar_t buf[512]{};
            ListView_GetItemText(hwnd, row, i, buf, 512);
            const int w = ListView_GetStringWidth(hwnd, buf);
            if (w > longest_w) { longest_w = w; longest = buf; }
        }
        problem(scene, L"はみ出し(一覧)", std::to_wstring(i) + L"列目 " + shorten(longest) + L" 幅 " + std::to_wstring(width[n]) + L"、要る幅 " + std::to_wstring(need[n]));
    }
}

// 詳細の欄: 折り返しはプログラムの側で済ませるので、欄の側で折り返しが起きていたら、幅の計算が合っていない
void check_detail(const std::wstring& scene, HWND hwnd) {
    const int lines = static_cast<int>(SendMessageW(hwnd, EM_GETLINECOUNT, 0, 0));
    const std::wstring all = window_text(hwnd);
    // 見出しと同じ位置から書き始めているか
    const DWORD margins = static_cast<DWORD>(SendMessageW(hwnd, EM_GETMARGINS, 0, 0));
    ++g_checked_controls;
    if (LOWORD(margins) < scale_dpi(18)) {
        problem(scene, L"詳細の欄の余白", L"左 " + std::to_wstring(LOWORD(margins)) + L"、決めた幅 " + std::to_wstring(scale_dpi(18)));
    }
    for (int i = 0; i + 1 < lines; ++i) {
        const LRESULT start = SendMessageW(hwnd, EM_LINEINDEX, static_cast<WPARAM>(i), 0);
        const LRESULT next = SendMessageW(hwnd, EM_LINEINDEX, static_cast<WPARAM>(i) + 1, 0);
        const LRESULT len = SendMessageW(hwnd, EM_LINELENGTH, static_cast<WPARAM>(start), 0);
        ++g_checked_texts;
        if (next - start == len) {
            problem(scene, L"欄の側の折り返し", shorten(all.substr(static_cast<size_t>(start), static_cast<size_t>(len))));
        }
    }
}

void check_controls(const std::wstring& scene, HWND parent) {
    for (HWND c : visible_children(parent)) {
        ++g_checked_controls;
        const std::wstring cls = class_of(c);
        if (cls == L"Static") check_static(scene, c);
        else if (cls == L"ComboBox") check_combo(scene, c);
        else if (cls == WC_LISTVIEWW) check_list(scene, c);
        else if (cls == L"Edit") {
            if (GetWindowLongPtrW(c, GWL_STYLE) & ES_MULTILINE) check_detail(scene, c);
            wchar_t cue[256]{};
            if (SendMessageW(c, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(cue), 256) && cue[0]) {
                RECT rc{};
                GetClientRect(c, &rc);
                const Extent need = measure_text(c, cue, DT_SINGLELINE);
                if (need.w > rc.right) {
                    problem(scene, L"はみ出し(入力の欄の薄い文)", shorten(cue) + L" 枠 " + std::to_wstring(rc.right) + L"、文 " + std::to_wstring(need.w));
                }
            }
        } else {
            check_controls(scene, c); // 中の窓(設定の画面)
        }
    }
    // 部品どうしの重なりと、中身の範囲からのはみ出し
    const auto children = visible_children(parent);
    const ScrollState view = scroll_view_state(parent);
    for (size_t i = 0; i < children.size(); ++i) {
        const RECT a = place_of(children[i], parent);
        if (class_of(children[i]) == L"SysHeader32") continue;
        if (a.right > view.width || a.bottom > view.height || a.left < 0 || a.top < 0) {
            problem(scene, L"窓の外", name_of(children[i]) + L" " + rect_text(a) + L"、中身の大きさ " + std::to_wstring(view.width) + L"x" + std::to_wstring(view.height));
        }
        for (size_t j = i + 1; j < children.size(); ++j) {
            const RECT b = place_of(children[j], parent);
            if (hits(a, b, 0, 0)) problem(scene, L"部品の重なり", name_of(children[i]) + L" と " + name_of(children[j]));
        }
    }
}

void check_drawn(const std::wstring& scene) {
    std::map<HWND, std::vector<probe::DrawnText>> by_window;
    for (const auto& d : probe::drawn()) {
        if (d.text.empty()) continue;
        auto& list = by_window[d.hwnd];
        const bool known = std::any_of(list.begin(), list.end(), [&](const probe::DrawnText& e) {
            return e.text == d.text && EqualRect(&e.box, &d.box);
        });
        if (!known) list.push_back(d);
    }
    for (const auto& [hwnd, list] : by_window) {
        const bool own_child = hwnd && IsWindow(hwnd);
        const auto children = own_child ? visible_children(hwnd) : std::vector<HWND>{};
        const ScrollState view = own_child ? scroll_view_state(hwnd) : ScrollState{};
        for (size_t i = 0; i < list.size(); ++i) {
            const auto& d = list[i];
            ++g_checked_texts;
            const int box_w = d.box.right - d.box.left;
            const int box_h = d.box.bottom - d.box.top;
            const std::wstring where = own_child ? class_of(hwnd) + L" #" + std::to_wstring(GetDlgCtrlID(hwnd)) : std::wstring(L"(窓が不明)");
            if (d.need_w > box_w) {
                problem(scene, L"はみ出し", shorten(d.text) + L" 枠 " + std::to_wstring(box_w) + L"、文 " + std::to_wstring(d.need_w) + L" / " + where);
            }
            if (d.need_h > box_h) {
                problem(scene, L"はみ出し(高さ)", shorten(d.text) + L" 枠 " + std::to_wstring(box_h) + L"、文 " + std::to_wstring(d.need_h) + L" / " + where);
            }
            if (view.width > 0 && (d.ink.right > view.width || d.ink.bottom > view.height || d.ink.left < 0 || d.ink.top < 0)) {
                problem(scene, L"窓の外", shorten(d.text) + L" " + rect_text(d.ink) + L" / " + where);
            }
            for (size_t j = i + 1; j < list.size(); ++j) {
                const int h = std::min(d.need_h, list[j].need_h);
                if (hits(d.ink, list[j].ink, 1, h / 4)) {
                    problem(scene, L"文の重なり", shorten(d.text) + rect_text(d.ink) + L" と " + shorten(list[j].text) + rect_text(list[j].ink) + L" / " + where);
                }
            }
            for (HWND c : children) {
                const RECT rc = place_of(c, hwnd);
                if (hits(d.ink, rc, 1, 2)) {
                    problem(scene, L"文と部品の重なり", shorten(d.text) + rect_text(d.ink) + L" と " + name_of(c) + rect_text(rc));
                }
            }
        }
    }
}

void measure(const std::wstring& scene, HWND root, bool picture = true) {
    pump();
    probe::drawn().clear();
    RedrawWindow(root, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    pump();
    if (probe::drawn().empty()) problem(scene, L"測れません", L"文が1つも描かれていません");
    check_drawn(scene);
    check_controls(scene, root);
    if (picture) save_window(root, scene);
}

void check_image(const std::wstring& scene) {
    const auto& list = probe::image_drawn();
    if (list.empty()) problem(scene, L"測れません", L"画像に文が1つも描かれていません");
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& t = list[i];
        ++g_checked_texts;
        if (t.text.empty()) continue;
        if (t.need_w > t.box.Width + 0.6f || t.fitted < static_cast<int>(t.text.size())) {
            wchar_t sizes[96]{};
            swprintf_s(sizes, L" 枠 %.0fx%.0f、文 %.0f、入った文字 %d/%d", t.box.Width, t.box.Height, t.need_w, t.fitted, static_cast<int>(t.text.size()));
            problem(scene, L"はみ出し(画像)", shorten(t.text) + sizes);
        }
        for (size_t j = i + 1; j < list.size(); ++j) {
            Gdiplus::RectF both;
            if (list[j].text.empty()) continue;
            if (Gdiplus::RectF::Intersect(both, t.ink, list[j].ink) && both.Width > 2.0f && both.Height > std::min(t.ink.Height, list[j].ink.Height) * 0.3f) {
                problem(scene, L"文の重なり(画像)", shorten(t.text) + L" と " + shorten(list[j].text));
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// 別の窓(設定・記録の概要)を開いて、中で何かをしてから閉じる
// ---------------------------------------------------------------------------------------------

std::wstring g_dialog_class;
std::function<void(HWND)> g_dialog_work;
int g_dialog_waits = 0;

void CALLBACK dialog_timer(HWND, UINT, UINT_PTR id, DWORD) {
    HWND dialog = FindWindowW(g_dialog_class.c_str(), nullptr);
    if (!dialog || !IsWindowVisible(dialog)) {
        if (++g_dialog_waits > 100) {
            KillTimer(nullptr, id);
            problem(L"", L"測れません", L"窓が開きません: " + g_dialog_class);
        }
        return;
    }
    KillTimer(nullptr, id);
    const auto work = std::exchange(g_dialog_work, nullptr);
    if (work) work(dialog);
    if (IsWindow(dialog)) SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
}

void with_dialog(int command, const wchar_t* cls, std::function<void(HWND)> work) {
    g_dialog_class = cls;
    g_dialog_work = std::move(work);
    g_dialog_waits = 0;
    SetTimer(nullptr, 0, 30, dialog_timer);
    SendMessageW(g_hwnd_main, WM_COMMAND, static_cast<WPARAM>(command), 0);
    pump();
}

constexpr const wchar_t* SETTINGS_CLASS = L"StuttometerSettingsWindowClass";
constexpr const wchar_t* SUMMARY_CLASS = L"StuttometerBenchmarkWindowClass";
constexpr int SET_CHK_AUTO_SAVE = 2027;
constexpr int SET_EDIT_AUTO_SAVE = 2028;
constexpr int SET_BTN_BROWSE = 2029;
constexpr int SET_BTN_RESET = 2015;
constexpr int SET_BTN_SAVE = 2017;
constexpr int SET_COMBO_PRESET = 2037;
constexpr int SET_COMBO_TRIG_MODE = 2022;
constexpr int SET_CHK_ADVANCED = 2018;
constexpr int SET_EDIT_TARGET_FPS = 2026;
constexpr int SET_COMBO_LANGUAGE = 2042;
constexpr int SET_COMBO_UI_SCALE = 2041;
constexpr int SET_COMBO_SAVE_UNIT = 2039;
constexpr int SET_COMBO_MAX_FILE = 2043;
constexpr int SET_COMBO_KEEP = 2044;
constexpr int SET_CHK_NETWORK = 2045;
constexpr int SET_COMBO_NETWORK_DELAY = 2046;
constexpr int SET_CHK_PC_INFO = 2047;
constexpr int SUMMARY_COPY = 3001;

HWND find_control(HWND root, int id) {
    for (HWND c = GetWindow(root, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (GetDlgCtrlID(c) == id) return c;
        if (HWND inner = find_control(c, id)) return inner;
    }
    return nullptr;
}

void choose(HWND dialog, int id, int index) {
    HWND combo = find_control(dialog, id);
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    SendMessageW(GetParent(combo), WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}

std::wstring chosen_text(HWND dialog, int id) {
    HWND combo = find_control(dialog, id);
    const WPARAM sel = static_cast<WPARAM>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    std::wstring text(static_cast<size_t>(SendMessageW(combo, CB_GETLBTEXTLEN, sel, 0)) + 1, L'\0');
    SendMessageW(combo, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(text.data()));
    text.resize(wcslen(text.c_str()));
    return text;
}

void press(HWND dialog, int id) {
    HWND button = find_control(dialog, id);
    SendMessageW(GetParent(button), WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(button));
}

void expect(bool ok, const std::wstring& what) {
    ++g_checked_controls;
    if (!ok) problem(L"動き", L"違います", what);
}

// ---------------------------------------------------------------------------------------------
// 作り物の記録とゲームの一覧
// ---------------------------------------------------------------------------------------------

ProcessList fake_processes() {
    return {
        { 1000, L"PathOfExileSteam.exe", L"Path of Exile 2" },
        { 1001, L"PathOfExile_x64Steam.exe", L"Path of Exile" },
        { 1002, L"explorer.exe", L"エクスプローラー" },
        { 1003, L"chrome.exe", L"新しいタブ - Google Chrome" },
    };
}

DiagnosticReport make_report(size_t index) {
    const auto& all = test::scenario_reports();
    DiagnosticReport r = all[index % all.size()];
    r.target_process = "PathOfExileSteam.exe";
    r.timestamp_utc = "2026-12-28T17:0" + std::to_string(index % 10) + ":12.345Z";
    return r;
}

void add_record(size_t index) {
    auto payload = std::make_unique<TriggerGuiPayload>();
    payload->report = make_report(index);
    SendMessageW(g_hwnd_main, WM_STUTTO_TRIGGER, 0, reinterpret_cast<LPARAM>(payload.release()));
}

void clear_records() {
    g_stutters.clear();
    g_selected_stutter_index = -1;
    g_next_stutter_id = 1;
    g_session_stutter_count = 0;
    g_session_audio_count = 0;
    g_session_network_count = 0;
    g_session_counts_network = false;
    g_has_received_data = false;
    g_capture_elapsed_seconds = 0;
    ListView_DeleteAllItems(g_h_list_stutters);
    update_inspector(-1);
    update_metrics_text();
}

void select_record(int index) {
    ListView_SetItemState(g_h_list_stutters, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(g_h_list_stutters, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(g_h_list_stutters, index, FALSE);
}

// 選択した行が、決めた色で塗られているか(実際に描かれた点の色を調べる)
void check_selected_row(const std::wstring& scene, int index) {
    RECT client{}, row{};
    GetClientRect(g_h_list_stutters, &client);
    ListView_GetItemRect(g_h_list_stutters, index, &row, LVIR_BOUNDS);
    HDC screen = GetDC(g_h_list_stutters);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
    const HGDIOBJ old = SelectObject(dc, bitmap);
    PrintWindow(g_h_list_stutters, dc, PW_CLIENTONLY);
    int found = 0, looked = 0;
    for (int x = row.left + 2; x < std::min<LONG>(row.right, client.right) - 2; x += 3) {
        ++looked;
        if (GetPixel(dc, x, row.top + 1) == COLOR_LIST_SEL) ++found;
    }
    // 選択した行は自分で描いているので、文字の書き始めの位置が、ほかの行とそろっているかも調べる
    const auto text_left = [&](int item, int column) {
        RECT cell{};
        ListView_GetSubItemRect(g_h_list_stutters, item, column, LVIR_BOUNDS, &cell);
        if (column == 0) ListView_GetItemRect(g_h_list_stutters, item, &cell, LVIR_LABEL);
        for (int x = cell.left + 2; x < cell.right - 2; ++x) {
            for (int y = cell.top + 1; y < cell.bottom - 1; ++y) {
                const COLORREF c = GetPixel(dc, x, y);
                if (GetRValue(c) + GetGValue(c) > 260) return x;
            }
        }
        return -1;
    };
    const auto text_of = [&](int item, int column) {
        std::array<wchar_t, 256> buf{};
        ListView_GetItemText(g_h_list_stutters, item, column, buf.data(), static_cast<int>(buf.size()));
        return std::wstring(buf.data());
    };
    const int count = ListView_GetItemCount(g_h_list_stutters);
    const int columns = Header_GetItemCount(ListView_GetHeader(g_h_list_stutters));
    for (int column = 0; column < columns; ++column) {
        for (int other = 0; other < count; ++other) {
            RECT r{};
            ListView_GetItemRect(g_h_list_stutters, other, &r, LVIR_BOUNDS);
            if (other == index || r.top < 30 || r.bottom > client.bottom) continue;
            const std::wstring a = text_of(index, column), b = text_of(other, column);
            if (a.empty() || b.empty() || a[0] != b[0]) continue; // 1文字目が同じ行どうしだけを比べる
            const int left_a = text_left(index, column), left_b = text_left(other, column);
            if (std::abs(left_a - left_b) > 1) {
                problem(scene, L"選択した行の文字の位置", std::to_wstring(column) + L"番目の列 " + std::to_wstring(left_a) + L" と " + std::to_wstring(left_b));
            }
            break;
        }
    }
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(g_h_list_stutters, screen);
    ++g_checked_controls;
    if (found * 10 < looked * 8) {
        problem(scene, L"選択した行の色", std::to_wstring(found) + L" / " + std::to_wstring(looked) + L" 点");
    }
}

// 起動した後に、対象の一覧が自動で埋まるか
void check_target_list(const std::wstring& scene) {
    for (int i = 0; i < 100 && SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0) == 0; ++i) {
        Sleep(50);
        pump();
    }
    expect(SendMessageW(g_h_combo_process, CB_GETCOUNT, 0, 0) >= 1, L"起動すると、対象の一覧が埋まる");
    expect(SendMessageW(g_h_combo_process, CB_GETCURSEL, 0, 0) >= 0, L"起動すると、対象のどれかが選択されている");
    measure(scene, g_hwnd_main);
}

NetworkSummary network_totals(NetworkStatus status) {
    NetworkSummary n;
    n.status = status;
    n.enable_error = status == NetworkStatus::Failed ? 1168u : 0u;
    if (status != NetworkStatus::Measured) return n;
    n.usual_ms = 128.4;
    n.max_ms = 12345.6;
    n.stopped_max_ms = 5210.3;
    n.responses = 54321;
    n.resent_packets = 1234;
    n.router_usual_ms = 0.8;
    n.router_max_ms = 412.6;
    n.router_replies = 3600;
    n.router_no_replies = 12;
    return n;
}

void fill_summary(SessionBenchmark& b) {
    b.retarget(1000);
    b.set_target_foreground(true, true, 1000);
    LARGE_INTEGER freq{}, now{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    uint64_t t = static_cast<uint64_t>(now.QuadPart);
    for (int i = 0; i < 60000; ++i) {
        const double ms = (i % 600 == 0) ? 48.7 : 16.67 + (i % 7) * 0.05;
        t += static_cast<uint64_t>(ms * static_cast<double>(freq.QuadPart) / 1000.0);
        b.ingest_frame(1000, ms, t);
    }
    const auto& all = test::scenario_reports();
    for (size_t i = 0; i < all.size(); ++i) {
        DiagnosticReport r = make_report(i);
        if (r.network) r.trigger.target_pid = 1000; // 概要の対象と同じアプリの記録にする
        b.ingest_report(r);
    }
    b.set_network(network_totals(NetworkStatus::Measured), b.network_generation());
}

// ---------------------------------------------------------------------------------------------
// 場面
// ---------------------------------------------------------------------------------------------

// 写しの名前に付ける、通信の記録の場所と種類(通信の記録でない時は空)
std::string network_name(const DiagnosticReport& r) {
    if (!r.network) return {};
    return "_" + std::string(network_place_to_string(r.network->place)) + (r.network->connection_lost ? "_lost" : "") + (r.network->mainly_stopped() ? "_gap" : "")
        + (r.network->late_reply() && r.network->missing_received_data() ? "_both" : "");
}

void main_screens(const std::wstring& lang) {
    const auto& all = test::scenario_reports();

    // 始める前
    clear_records();
    update_session_ui_state(GuiSessionState::IDLE);
    handle_processes_updated(std::make_unique<ProcessList>(fake_processes()));
    SendMessageW(g_h_combo_process, CB_SETCURSEL, 1, 0);
    measure(lang + L"_01_始める前", g_hwnd_main);
    // 使い方とフレーム生成の案内は長いので、下側の欄を一番下までスクロールした所も写す
    SendMessageW(g_h_edit_inspector, WM_VSCROLL, SB_BOTTOM, 0);
    measure(lang + L"_01b_始める前_案内の下側", g_hwnd_main);
    SendMessageW(g_h_edit_inspector, WM_VSCROLL, SB_TOP, 0);

    // 待機中
    g_armed_target_name = "PathOfExileSteam.exe";
    g_session_counts_network = true;
    g_is_target_waiting = true;
    update_session_ui_state(GuiSessionState::RUNNING);
    g_is_target_waiting = true;
    update_metrics_text();
    measure(lang + L"_02_待機中", g_hwnd_main);
    g_degraded_banner_active = true;
    relayout_main_window();
    measure(lang + L"_02b_待機中_一部だけ", g_hwnd_main, false);
    g_degraded_banner_active = false;
    relayout_main_window();

    // 記録中(まだ記録が無い)
    g_is_target_waiting = false;
    g_target_attach_tick = GetTickCount64() - 754000;
    update_session_ui_state(GuiSessionState::RUNNING);
    update_metrics_text();
    measure(lang + L"_03_記録中_まだ無い", g_hwnd_main);

    // 記録中(全部の種類の記録)
    for (size_t i = 0; i < all.size(); ++i) add_record(i);
    const auto network_records = static_cast<uint32_t>(std::count_if(all.begin(), all.end(), [](const auto& r) { return r.network.has_value(); }));
    expect(g_session_network_count == network_records && g_session_stutter_count + g_session_audio_count + network_records == all.size(),
           L"通信の件数は、カクつきと別に数える: " + std::to_wstring(g_session_network_count));
    g_target_attach_tick = GetTickCount64() - 3725000; // 1時間を超えた時の、長い時間の表示
    g_session_stutter_count = 1234;
    g_session_audio_count = 567;
    g_session_network_count = 890;
    update_metrics_text();
    measure(lang + L"_04_記録中", g_hwnd_main);

    // 停止中・一部だけの記録
    update_session_ui_state(GuiSessionState::STOPPING);
    measure(lang + L"_05_停止しています", g_hwnd_main, false);
    for (const auto [state, name] : { std::pair{ GuiSessionState::DEGRADED_USER_ONLY, L"_06_一部だけ記録" },
                                      std::pair{ GuiSessionState::DEGRADED_KERNEL_ONLY, L"_06b_一部だけ記録" } }) {
        update_session_ui_state(state);
        measure(lang + name, g_hwnd_main);
    }
    for (const uint32_t code : { 5u, 183u, 1450u, 87u, 9999u }) {
        g_degraded_banner_text = trf("banner.kernel_failed_full", { { "reason", format_etw_banner_reason(code) } });
        measure(lang + L"_06c_始められない理由", g_hwnd_main, false);
        g_degraded_banner_text = trf("banner.user_failed", { { "reason", format_etw_banner_reason(code) } });
        measure(lang + L"_06c_始められない理由", g_hwnd_main, false);
    }

    // 停止後。全部の記録を1つずつ選んで、詳細の欄と見出しを調べる
    update_session_ui_state(GuiSessionState::IDLE);
    std::set<std::string> pictured;
    for (int i = 0; i < ListView_GetItemCount(g_h_list_stutters); ++i) {
        select_record(i);
        const int index = get_stutter_index_from_listview(i);
        std::string kind = index >= 0 ? g_stutters[static_cast<size_t>(index)].top_hypothesis : std::string();
        if (index >= 0) kind += network_name(*g_stutters[static_cast<size_t>(index)].report);
        const bool picture = pictured.insert(kind).second;
        measure(lang + L"_07_停止後_" + utf8_to_wstring(kind), g_hwnd_main, picture);
        check_selected_row(lang + L"_07_停止後_" + utf8_to_wstring(kind), i);
    }

    // 見つけ方ごとの、右上の表示
    for (const auto preset : { DetectionPreset::COMPETITIVE, DetectionPreset::CONSERVATIVE, DetectionPreset::FORENSIC, DetectionPreset::CUSTOM, DetectionPreset::BALANCED }) {
        g_settings_config.detection_preset = preset;
        relayout_main_window();
        measure(lang + L"_09_見つけ方", g_hwnd_main, false);
    }
    g_settings_config.frame_trigger_mode = FrameTriggerMode::STATIC_ONLY;
    for (const bool manual : { false, true }) {
        g_settings_config.present_threshold_manual = manual;
        relayout_main_window();
        measure(lang + L"_09_見つけ方", g_hwnd_main, false);
    }
    g_settings_config.frame_trigger_mode = FrameTriggerMode::HYBRID;
    g_settings_config.present_threshold_manual = false;
    relayout_main_window();
}

void settings_screens(const std::wstring& lang) {
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        measure(lang + L"_10_設定", dialog);
        for (int delay = 0; delay < 6; ++delay) {
            choose(dialog, SET_COMBO_NETWORK_DELAY, delay);
            measure(lang + L"_10_設定_通信", dialog, false);
        }
        SendMessageW(find_control(dialog, SET_CHK_NETWORK), BM_CLICK, 0, 0);
        measure(lang + L"_10f_設定_通信を検出しない", dialog);
        SendMessageW(find_control(dialog, SET_CHK_NETWORK), BM_CLICK, 0, 0);
        for (int preset = 0; preset < 4; ++preset) {
            choose(dialog, SET_COMBO_PRESET, preset);
            measure(lang + L"_10b_設定_見つけ方", dialog, false);
        }
        // 1ファイルの最大サイズと保持するファイル数の、全部の組み合わせ。カクつき1件ごとの時と、自動で保存しない時
        for (int size = 0; size < 6; ++size) {
            choose(dialog, SET_COMBO_MAX_FILE, size);
            for (int keep = 0; keep < 6; ++keep) {
                choose(dialog, SET_COMBO_KEEP, keep);
                measure(lang + L"_10c_設定_保持するファイル数", dialog, false);
            }
        }
        choose(dialog, SET_COMBO_SAVE_UNIT, 0);
        measure(lang + L"_10d_設定_1件ごと", dialog);
        SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0);
        measure(lang + L"_10e_設定_自動で保存しない", dialog);
    });
    g_advanced_unlocked = true;
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        measure(lang + L"_11_設定_詳細", dialog);
        for (int preset = 0; preset < 5; ++preset) {
            for (int mode = 0; mode < 3; ++mode) {
                choose(dialog, SET_COMBO_PRESET, preset);
                choose(dialog, SET_COMBO_TRIG_MODE, mode);
                measure(lang + L"_11b_設定_詳細", dialog, false);
            }
        }
    });
    g_advanced_unlocked = false;
}

void summary_screens(const std::wstring& lang) {
    auto benchmark = g_controller->get_session_benchmark();
    benchmark->reset();
    benchmark->retarget(0);
    with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) { measure(lang + L"_12_概要_記録なし", dialog); });
    benchmark->retarget(1000);
    with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) { measure(lang + L"_12b_概要_待っている時", dialog); });
    // 記録がある時の概要。通信を計測できない時は、その理由が画面とコピーの文の両方に入る
    fill_summary(*benchmark);
    for (const auto status : { NetworkStatus::Off, NetworkStatus::AllApps, NetworkStatus::GameNotFound, NetworkStatus::NoConnection, NetworkStatus::Failed }) {
        const NetworkSummary network = network_totals(status);
        benchmark->set_network(network, benchmark->network_generation());
        const std::wstring scene = lang + L"_12c_概要_通信を計測できない時_" + std::to_wstring(static_cast<int>(status));
        const std::wstring reason = ui::network_not_measured(network);
        with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) {
            measure(scene, dialog);
            const bool drawn = std::any_of(probe::drawn().begin(), probe::drawn().end(), [&](const probe::DrawnText& d) { return d.text.find(reason) != std::wstring::npos; });
            if (drawn != (status != NetworkStatus::Off)) problem(scene, L"理由の表示", reason);
        });
        const std::wstring copied = utf8_to_wstring(benchmark->get_summary(false).to_markdown());
        if (copied.find(reason) == std::wstring::npos) problem(scene, L"コピーの文に理由が無い", reason);
    }
    fill_summary(*benchmark);
    with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) { measure(lang + L"_13_概要", dialog); });
    const auto& all = test::scenario_reports();
    const auto records = std::count_if(all.begin(), all.end(), [](const DiagnosticReport& r) { return r.network.has_value(); });
    const BenchmarkSummary filled = benchmark->get_summary(false);
    if (records == 0 || !filled.network || filled.network->recorded() != static_cast<uint64_t>(records)) problem(lang + L"_13_概要", L"通信の件数", std::to_wstring(records));
    say(L"  コピーする「概要」の文:");
    say(utf8_to_wstring(benchmark->get_summary(false).to_markdown()));
    benchmark->reset();
}

void toast_screens(const std::wstring& lang) {
    const auto& all = test::scenario_reports();
    std::set<std::string> pictured;
    for (size_t i = 0; i < all.size(); ++i) {
        const DiagnosticReport r = make_report(i);
        const std::string kind = (r.diagnoses.empty() ? std::string("none") : r.diagnoses[0].hypothesis) + network_name(r);
        g_osd_toast.show(r, 3500, OsdPosition::TOP_RIGHT);
        measure(lang + L"_14_通知_" + utf8_to_wstring(kind), g_osd_toast.hwnd(), pictured.insert(kind).second);
    }
    g_osd_toast.hide();
}

void image_screens(const std::wstring& lang) {
    const auto& all = test::scenario_reports();
    std::set<std::string> pictured;
    for (size_t i = 0; i < all.size(); ++i) {
        const DiagnosticReport r = make_report(i);
        const std::string kind = (r.diagnoses.empty() ? std::string("none") : r.diagnoses[0].hypothesis) + network_name(r);
        const std::wstring scene = lang + L"_15_画像_" + utf8_to_wstring(kind);
        probe::image_drawn().clear();
        const auto png = CardRenderer::render_card_to_png_bytes(r, {});
        if (png.empty()) problem(scene, L"測れません", L"画像を作れません");
        check_image(scene);
        if (pictured.insert(kind).second) {
            FILE* f = nullptr;
            if (_wfopen_s(&f, (g_dir / (scene + L".png")).c_str(), L"wb") == 0 && f) {
                std::fwrite(png.data(), 1, png.size(), f);
                std::fclose(f);
            }
        }
    }
}

// 画面が小さい PC。窓を縮めて、全部の所をスクロールで表示できるか
void small_display(const std::wstring& lang) {
    const RECT narrow{ 0, 0, 1024, 600 };
    set_work_area_for_test(narrow);
    SetWindowPos(g_hwnd_main, nullptr, 0, 0, 1024, 600, SWP_NOZORDER | SWP_NOACTIVATE);
    pump();
    auto scroll_to_end = [&](HWND hwnd, const std::wstring& name) {
        RECT outer{};
        GetWindowRect(hwnd, &outer);
        expect(outer.right - outer.left <= 1024 && outer.bottom - outer.top <= 600, name + L": 窓が画面に収まらない " + rect_text(outer));
        RECT client{};
        GetClientRect(hwnd, &client);
        const ScrollState at_start = scroll_view_state(hwnd);
        for (int i = 0; i < 400; ++i) {
            SendMessageW(hwnd, WM_VSCROLL, SB_LINEDOWN, 0);
            SendMessageW(hwnd, WM_HSCROLL, SB_LINERIGHT, 0);
        }
        const ScrollState at_end = scroll_view_state(hwnd);
        expect(at_end.x + client.right >= at_start.width && at_end.y + client.bottom >= at_start.height,
               name + L": 端まで動かせない(" + std::to_wstring(at_end.x + client.right) + L"/" + std::to_wstring(at_start.width) + L"、" +
               std::to_wstring(at_end.y + client.bottom) + L"/" + std::to_wstring(at_start.height) + L")");
    };
    measure(lang + L"_16_小さい画面", g_hwnd_main);
    scroll_to_end(g_hwnd_main, L"メイン");
    measure(lang + L"_16b_小さい画面_端まで", g_hwnd_main);
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        measure(lang + L"_17_小さい画面_設定", dialog);
        HWND content = FindWindowExW(dialog, nullptr, L"StuttometerSettingsContentClass", nullptr);
        scroll_to_end(content ? content : dialog, L"設定");
        measure(lang + L"_17b_小さい画面_設定_端まで", dialog);
    });
    with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) {
        measure(lang + L"_18_小さい画面_概要", dialog);
        scroll_to_end(dialog, L"記録の概要");
        measure(lang + L"_18b_小さい画面_概要_端まで", dialog);
    });
    set_work_area_for_test(RECT{});
}

void switch_language(const std::string& id) {
    const auto languages = i18n::available_languages();
    const auto it = std::find_if(languages.begin(), languages.end(), [&](const auto& l) { return l.id == id; });
    expect(it != languages.end(), L"言語の一覧に無い: " + utf8_to_wstring(id));
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        choose(dialog, SET_COMBO_LANGUAGE, static_cast<int>(it - languages.begin()));
        press(dialog, SET_BTN_SAVE);
    });
    expect(i18n::current_language().id == id, L"言語が変わらない");
    expect(g_language == id, L"設定の言語が変わらない");
}

// ---------------------------------------------------------------------------------------------
// 起動した時に表示する、保存先の案内(Windows 標準の小さな画面)
// ---------------------------------------------------------------------------------------------

using NoticeStep = std::function<void(HWND)>;
std::vector<NoticeStep> g_notice_steps; // 案内が表示されるたびに、順に1つずつ使う
size_t g_notice_step = 0;
size_t g_notices_before = 0;

HWND find_notice() {
    HWND notice = FindWindowW(L"#32770", tr("app.window_title"));
    return notice && IsWindowVisible(notice) ? notice : nullptr;
}

void CALLBACK notice_timer(HWND, UINT, UINT_PTR id, DWORD) {
    HWND notice = find_notice();
    if (notice && probe::task_dialogs().size() == g_notices_before + g_notice_step + 1) {
        if (g_notice_step < g_notice_steps.size()) {
            const NoticeStep step = g_notice_steps[g_notice_step++];
            step(notice);
            return;
        }
        KillTimer(nullptr, id);
        problem(L"", L"動きが違います", L"案内が余分に表示される");
        SendMessageW(notice, TDM_CLICK_BUTTON, IDCANCEL, 0);
    } else if (++g_dialog_waits > 100) {
        KillTimer(nullptr, id);
        problem(L"", L"測れません", L"案内が表示されません");
        if (notice) SendMessageW(notice, TDM_CLICK_BUTTON, IDCANCEL, 0);
    }
}

// 案内を表示させて、表示されるたびに steps を順に動かす。表示した回数を返す
size_t with_notice(std::vector<NoticeStep> steps) {
    g_notice_steps = std::move(steps);
    g_notice_step = 0;
    g_notices_before = probe::task_dialogs().size();
    g_dialog_waits = 0;
    const UINT_PTR timer = SetTimer(nullptr, 0, 30, notice_timer);
    SendMessageW(g_hwnd_main, WM_STUTTO_SAVE_NOTICE, 0, 0);
    KillTimer(nullptr, timer);
    pump();
    return probe::task_dialogs().size() - g_notices_before;
}

constexpr int NOTICE_CHANGE = 101;
constexpr int QUESTION_YES = 102; // PC とゲームの設定の情報を「保存する」
void click_notice(HWND notice, int id) { SendMessageW(notice, TDM_CLICK_BUTTON, static_cast<WPARAM>(id), 0); }

// 案内の写し。閉じるところまで行う
void notice_picture(const std::wstring& name) {
    with_notice({ [&](HWND notice) {
        save_window(notice, name);
        RECT rc{};
        GetWindowRect(notice, &rc);
        say(L"  案内の大きさ " + std::to_wstring(rc.right - rc.left) + L"x" + std::to_wstring(rc.bottom - rc.top) + L" " + name);
        click_notice(notice, IDCANCEL);
    } });
}

std::string settings_file() {
    std::ifstream in(g_settings_file_path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_settings(const nlohmann::json& j) {
    std::ofstream(g_settings_file_path) << j.dump(2);
}

void reload_settings() {
    g_settings_config = GuiConfig{};
    g_hide_save_notice = false;
    load_user_settings();
}

// 同意の画面で「保存しない」と答えた後と同じにする
void refuse_pc_info() {
    g_settings_config.pc_info_consent = PcInfoConsent::NO;
    save_user_settings();
}

std::wstring detail_text() {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(g_h_edit_inspector)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(g_h_edit_inspector, text.data(), static_cast<int>(text.size()))));
    return text;
}

// text の中に part があるか(欄の幅で折り返した所と、空白は無視する)
bool has(std::wstring text, std::wstring part) {
    for (auto* s : { &text, &part }) std::erase_if(*s, [](wchar_t c) { return c == L' ' || c == L'\r' || c == L'\n'; });
    return text.find(part) != std::wstring::npos;
}

// 記録の保存先と、起動した時の案内
void save_folder() {
    const std::wstring default_dir = resolve_default_reports_dir();
    const std::wstring app_dir = resolve_app_reports_dir();
    expect(app_dir == (g_dir / L"appdata" / L"Stuttometer" / L"Reports").native(), L"書き込めない時の場所: " + app_dir);

    // 初めて起動した時に表示した案内(start_timer で、開始/停止キーを使って閉じた)
    expect(probe::task_dialogs().size() == 1, L"初めて起動した時に、案内を1回表示する(開始/停止キーで閉じた時は、同意の画面を続けて表示しない)");
    if (!probe::task_dialogs().empty()) {
        const auto& d = probe::task_dialogs().front();
        expect(has(d.content, default_dir), L"案内に、今の保存先を表示する: " + d.content);
        expect(d.check_box == tr("notice.hide") && !d.checked, L"「次回から表示しない」は、初めは空");
        expect(d.buttons == std::vector<std::wstring>{ tr("notice.change"), tr("notice.close") }, L"案内のボタン");
        expect(d.footer.empty(), L"問題が無い時は、注意を表示しない: " + d.footer);
    }
    expect(save_notice_wanted(), L"チェックマークを入れるまで、次も表示する");
    expect(close_save_notice(), L"案内が無い時は、開始/停止キーを使える");
    refuse_pc_info(); // ここでは、保存先の案内だけを調べる

    // フォルダを選択しなかった時・選択した時・選択し直した時
    const std::wstring picked = (g_dir / L"別の場所 A&B").native();
    std::filesystem::create_directories(picked);
    std::vector<std::wstring> asked;
    std::wstring answer;
    set_save_dir_picker_for_test([&](HWND, const std::wstring& current) {
        asked.push_back(current);
        // 設定の画面から選択している時は、設定の画面がある間ずっと、開始/停止キーを使わない(元のアプリと同じ)
        expect(!close_save_notice() || (g_h_settings_dlg && IsWindow(g_h_settings_dlg)), L"フォルダを選択している間は、開始/停止キーを使わない");
        return answer;
    });
    size_t shown = with_notice({
        [&](HWND notice) { SendMessageW(notice, TDM_CLICK_VERIFICATION, TRUE, 0); click_notice(notice, NOTICE_CHANGE); },
        [&](HWND notice) {
            expect(probe::task_dialogs().back().checked, L"選択しなかった時も、チェックマークは残る");
            expect(has(probe::task_dialogs().back().content, default_dir), L"選択しなかった時は、保存先は変わらない");
            SendMessageW(notice, TDM_CLICK_VERIFICATION, FALSE, 0);
            answer = picked;
            click_notice(notice, NOTICE_CHANGE);
        },
        [&](HWND notice) {
            expect(has(probe::task_dialogs().back().content, picked), L"選択した保存先を、案内に表示する");
            expect(!probe::task_dialogs().back().checked, L"外したチェックマークは、外れたまま");
            expect(has(detail_text(), picked), L"選択した保存先を、メイン画面に表示する");
            expect(nlohmann::json::parse(settings_file()).value("auto_save_dir", "") == wstring_to_utf8(picked), L"選択すると、すぐ設定ファイルに保存する");
            click_notice(notice, IDCANCEL);
        } });
    expect(shown == 3 && asked == std::vector<std::wstring>{ L"", L"" }, L"案内を表示した回数: " + std::to_wstring(shown));
    expect(g_settings_config.output_dir == picked && !g_settings_config.auto_save_default_dir, L"選択した保存先になる");
    expect(!g_hide_save_notice && save_notice_wanted(), L"チェックマークを入れていない時は、次も表示する");
    reload_settings();
    expect(g_settings_config.output_dir == picked && save_notice_wanted(), L"設定ファイルから、選択した保存先を読み込む");

    // 「次回から表示しない」
    shown = with_notice({ [&](HWND notice) {
        SendMessageW(notice, TDM_CLICK_VERIFICATION, TRUE, 0);
        SendMessageW(g_hwnd_main, WM_HOTKEY, 0, 0); // 開始/停止キーで閉じた時も、チェックマークは効く
    } });
    expect(shown == 1 && g_hide_save_notice && !save_notice_wanted(), L"チェックマークを入れると、次から表示しない");
    expect(with_notice({}) == 0, L"チェックマークを入れた後は、表示しない");
    reload_settings();
    expect(!save_notice_wanted(), L"次に起動した時も、表示しない");

    // 設定の画面の「参照」と、「デフォルト値に戻す」
    const std::wstring other = (g_dir / L"設定で選択").native();
    asked.clear();
    answer = other;
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        press(dialog, SET_BTN_BROWSE);
        expect(window_text(find_control(dialog, SET_EDIT_AUTO_SAVE)) == other, L"「参照」で選択した保存先を、欄に表示する");
        press(dialog, SET_BTN_SAVE);
    });
    expect(asked == std::vector<std::wstring>{ picked }, L"「参照」は、今の保存先から表示する");
    expect(g_settings_config.output_dir == other && g_hide_save_notice, L"設定で選択した保存先になる(案内の設定は変わらない)");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        press(dialog, SET_BTN_RESET);
        press(dialog, SET_BTN_SAVE);
    });
    expect(g_settings_config.output_dir == default_dir && g_settings_config.auto_save_default_dir, L"デフォルト値に戻すと、初めの保存先になる");
    expect(save_notice_wanted(), L"デフォルト値に戻すと、また案内を表示する");
    set_save_dir_picker_for_test(nullptr);

    // 自動で保存しない時は、案内を表示しない
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0);
        press(dialog, SET_BTN_SAVE);
    });
    expect(g_settings_config.output_dir.empty() && !save_notice_wanted() && with_notice({}) == 0, L"自動で保存しない時は、案内を表示しない");
    reload_settings();
    expect(g_settings_config.output_dir.empty(), L"自動で保存しない設定は、次に起動した時も変わらない");

    // 「ドキュメント」の場所が変わった時と、元の Stuttometer の設定ファイルを読んだ時
    nlohmann::json j = nlohmann::json::parse(settings_file());
    j["auto_save_default_dir"] = true;
    j["auto_save_dir"] = "C:\\old\\Documents\\Stuttometer";
    write_settings(j);
    reload_settings();
    expect(g_settings_config.output_dir == default_dir, L"初めの保存先は、起動するたびに場所を調べる: " + g_settings_config.output_dir);
    const auto original = [&](const std::wstring& dir) {
        nlohmann::json o = j;
        for (const char* name : { "language", "auto_save_default_dir", "hide_save_notice", "save_pc_info", "enable_network", "network_delay_ms" }) o.erase(name);
        o["auto_save_dir"] = wstring_to_utf8(dir);
        write_settings(o);
        reload_settings();
        return g_settings_config.output_dir;
    };
    expect(original(app_dir) == default_dir && g_settings_config.auto_save_default_dir, L"元のアプリの初めの保存先は、日本語版の初めの保存先になる");
    expect(original(picked) == picked && !g_settings_config.auto_save_default_dir, L"元のアプリで選択した保存先は、そのまま使う");
    expect(original(L"") == default_dir && save_notice_wanted(), L"元のアプリで自動で保存していない時は、初めの保存先に保存する");
    expect(pc_info_question_wanted() && g_settings_config.enable_network && g_settings_config.network_delay_ms == 150, L"元のアプリの設定を引き継いだ時も、同意の画面を表示し、通信の遅延を検出する");
    refuse_pc_info();

    // 保存先に書き込めない時
    const std::filesystem::path blocked = g_dir / L"同じ名前のファイル";
    std::ofstream(blocked) << "x";
    g_settings_config.output_dir = (blocked / L"Stuttometer").native();
    g_settings_config.auto_save_default_dir = false;
    GuiConfig cfg = g_settings_config;
    g_controller->use_writable_save_dir(cfg);
    pump();
    expect(cfg.output_dir == app_dir && std::filesystem::is_directory(app_dir), L"書き込めない時は、アプリ専用のフォルダに保存する: " + cfg.output_dir);
    const std::wstring detail = detail_text();
    const size_t line = detail.find(tr("detail.save_to"));
    expect(line != std::wstring::npos && has(detail.substr(line, detail.find(L'\r', line) - line), app_dir), L"「記録の保存先」に、実際に保存しているフォルダを表示する");
    expect(has(detail_text(), trf("log.save_dir_spare", { { "folder", g_settings_config.output_dir }, { "other", app_dir } })), L"書き込めない事を知らせる");
    expect(g_controller->save_dir_in_use(g_settings_config.output_dir) == app_dir, L"実際に保存しているフォルダを表示する");
    expect(g_controller->save_dir_in_use(picked) == picked, L"保存先を変更した後は、変更した場所を表示する");
    notice_picture(L"ja_20b_保存先の案内_書き込めない時");
    expect(probe::task_dialogs().back().footer == tr("notice.unwritable"), L"書き込めない時は、案内に注意を表示する");
    g_settings_config.output_dir = picked;
    cfg = g_settings_config;
    g_controller->use_writable_save_dir(cfg);
    expect(cfg.output_dir == picked && g_controller->save_dir_in_use(picked) == picked, L"書き込める時は、保存先を変えない");

    // 初めの状態に戻す
    {
        std::lock_guard<std::mutex> lock(g_engine_logs_mutex);
        g_engine_logs.clear();
    }
    clear_records();
    DeleteFileW(g_settings_file_path.c_str());
    reload_settings();
    update_inspector(-1);
    expect(g_settings_config.output_dir == default_dir, L"設定ファイルが無い時は、初めの保存先");
}

// PC とゲームの設定の情報を保存してよいかを聞く画面
void pc_info_question() {
    using Consent = PcInfoConsent;
    const auto consent = [] { return g_settings_config.pc_info_consent; };
    const std::filesystem::path file = std::filesystem::path(g_settings_config.output_dir) / PC_INFO_FILE_NAME;
    const auto saved = [&file] { return std::filesystem::exists(file); };
    const auto in_file = [] { return settings_file().find("save_pc_info") != std::string::npos; };
    const NoticeStep close = [](HWND notice) { click_notice(notice, IDCANCEL); };
    expect(consent() == Consent::NOT_ASKED && !saved(), L"初めは、まだ聞いていない");

    // 保存先の案内を閉じた後に表示する。答えずに開始/停止キーで閉じた時は、次に起動した時に、もう一度聞く
    size_t shown = with_notice({ close, [&](HWND) {
        const auto& d = probe::task_dialogs().back();
        expect(d.instruction == tr("consent.title") && d.title == tr("app.window_title"), L"同意の画面の見出し: " + d.instruction);
        expect(d.buttons == std::vector<std::wstring>{ tr("consent.yes"), tr("consent.no") }, L"同意の画面のボタン");
        for (const char* key : { "consent.purpose", "consent.place", "consent.not_sent", "consent.saved", "consent.saved_parts", "consent.saved_windows", "consent.saved_network",
                                 "consent.saved_games", "consent.not_saved", "consent.not_saved_names", "consent.later" }) {
            expect(d.content.find(tr(key)) != std::wstring::npos, L"同意の画面の文が足りない: " + utf8_to_wstring(key));
        }
        expect(d.check_box.empty() && d.footer.empty(), L"同意の画面には、チェックマークの欄と注意は無い");
        SendMessageW(g_hwnd_main, WM_HOTKEY, 0, 0);
    } });
    expect(shown == 2 && consent() == Consent::NOT_ASKED && !in_file() && !saved(), L"答えずに閉じた時は、答えとして扱わない");

    // 「保存しない」・「×」・Esc キー。どれも「保存しない」で、次からは聞かない
    g_hide_save_notice = true; // 保存先の案内を表示しない事にしている人にも聞く
    for (const auto& [name, refuse] : { std::pair<std::wstring, NoticeStep>{ L"「保存しない」", close },
                                        std::pair<std::wstring, NoticeStep>{ L"「×」", [](HWND question) { PostMessageW(question, WM_SYSCOMMAND, SC_CLOSE, 0); } },
                                        std::pair<std::wstring, NoticeStep>{ L"Esc キー", [](HWND question) { PostMessageW(question, WM_KEYDOWN, VK_ESCAPE, 1); } } }) {
        g_settings_config.pc_info_consent = Consent::NOT_ASKED;
        shown = with_notice({ refuse });
        expect(shown == 1 && consent() == Consent::NO && in_file() && !saved(), name + L"を押した時は、保存しない");
        reload_settings();
        expect(consent() == Consent::NO && !pc_info_question_wanted(), name + L"を押した後は、次に起動した時も聞かない");
        g_hide_save_notice = true;
    }

    // 「保存する」。すぐにファイルを作る
    g_settings_config.pc_info_consent = Consent::NOT_ASKED;
    shown = with_notice({ [](HWND question) { click_notice(question, QUESTION_YES); } });
    expect(shown == 1 && consent() == Consent::YES && saved(), L"「保存する」を押すと、すぐに保存する");
    reload_settings();
    g_hide_save_notice = true;
    expect(consent() == Consent::YES && with_notice({}) == 0, L"「保存する」を押した後は、次に起動した時は聞かない");

    // 記録の概要の「概要をコピー」に、情報も付ける
    const auto copied = [] {
        probe::copied_text().clear();
        with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) { press(dialog, SUMMARY_COPY); });
        return probe::copied_text();
    };
    const std::wstring heading = trf("pcinfo.title", { { "time", L"" } }).substr(0, 8);
    std::wstring text = copied();
    const std::wstring top = std::wstring(L"# ") + tr("copy.title");
    expect(text.starts_with(top) && text.find(heading) != std::wstring::npos && text.find(heading) > top.size(), L"コピーした文に、概要と情報が入る: " + text.substr(0, 80));

    // 設定の画面で変更する
    std::filesystem::remove(file);
    const auto in_settings = [](const std::function<void(HWND)>& work, bool checked) {
        with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
            HWND box = find_control(dialog, SET_CHK_PC_INFO);
            expect((SendMessageW(box, BM_GETCHECK, 0, 0) == BST_CHECKED) == checked, L"設定の画面のチェックマークが、今の答えと同じ");
            work(dialog);
            press(dialog, SET_BTN_SAVE);
        });
    };
    const auto toggle = [](HWND dialog) { SendMessageW(find_control(dialog, SET_CHK_PC_INFO), BM_CLICK, 0, 0); };
    in_settings([](HWND) {}, true);
    expect(consent() == Consent::YES && !saved(), L"設定を変えずに保存した時は、書き直さない");
    in_settings([](HWND dialog) { press(dialog, SET_BTN_RESET); }, true);
    expect(consent() == Consent::YES, L"「デフォルト値に戻す」では、答えは変わらない");
    in_settings([](HWND dialog) {
        SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0);
        expect(!IsWindowEnabled(find_control(dialog, SET_CHK_PC_INFO)), L"自動で保存しない時は、情報の欄も選択できない");
    }, true);
    expect(consent() == Consent::YES && !g_settings_config.saves_pc_info() && copied().find(heading) == std::wstring::npos, L"自動で保存しない時は、情報も保存しない");
    in_settings([](HWND dialog) { SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0); }, true);
    in_settings(toggle, true);
    expect(consent() == Consent::NO && !saved() && copied().find(heading) == std::wstring::npos, L"チェックマークを外すと、保存しない");
    in_settings(toggle, false);
    expect(consent() == Consent::YES && saved(), L"チェックマークを入れると、すぐに保存する");

    // まだ聞いていない時に、設定の画面を使った時
    g_settings_config.pc_info_consent = Consent::NOT_ASKED;
    in_settings([](HWND) {}, false);
    expect(consent() == Consent::NOT_ASKED, L"設定でチェックマークを入れていない時は、次に起動した時に聞く");
    in_settings([&](HWND dialog) { SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0); }, false);
    g_hide_save_notice = true;
    expect(!pc_info_question_wanted() && with_notice({}) == 0, L"自動で保存しない時は、聞かない");

    // 初めの状態に戻す(ほかのテストでは、同意の画面を表示しない)
    std::filesystem::remove_all(file.parent_path());
    DeleteFileW(g_settings_file_path.c_str());
    reload_settings();
    refuse_pc_info();
}

// 通信の遅延を検出する設定
void network_settings() {
    const auto is = [](bool enabled, uint32_t ms) { return g_settings_config.enable_network == enabled && g_settings_config.network_delay_ms == ms; };
    expect(is(true, 150), L"初めは、150 ミリ秒以上の遅延を検出する");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        HWND box = find_control(dialog, SET_CHK_NETWORK);
        HWND delay = find_control(dialog, SET_COMBO_NETWORK_DELAY);
        expect(SendMessageW(box, BM_GETCHECK, 0, 0) == BST_CHECKED && IsWindowEnabled(delay), L"初めは、チェックマークが入っている");
        expect(chosen_text(dialog, SET_COMBO_NETWORK_DELAY) == trf("settings.network_delay", { { "ms", 150 } }), L"通信の遅延の欄: " + chosen_text(dialog, SET_COMBO_NETWORK_DELAY));
        choose(dialog, SET_COMBO_NETWORK_DELAY, 5);
        SendMessageW(box, BM_CLICK, 0, 0);
        expect(!IsWindowEnabled(delay), L"検出しない時は、ミリ秒を選択できない");
        press(dialog, SET_BTN_SAVE);
    });
    expect(is(false, 1000), L"選択した値になる");
    reload_settings();
    expect(is(false, 1000), L"設定ファイルから、選択した値を読み込む");
    const nlohmann::json in_records = serialize_gui_settings_to_json(g_settings_config, g_hotkey_vk, g_hotkey_mods, true, false);
    expect(!in_records.contains("enable_network") && !in_records.contains("network_delay_ms") && !in_records.contains("save_pc_info"), L"記録の中の設定の写しには入れない");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        press(dialog, SET_BTN_RESET);
        expect(IsWindowEnabled(find_control(dialog, SET_COMBO_NETWORK_DELAY)) != FALSE, L"デフォルト値に戻すと、ミリ秒を選択できる");
        press(dialog, SET_BTN_SAVE);
    });
    expect(is(true, 150), L"デフォルト値に戻すと、150 ミリ秒になる");
    refuse_pc_info();
}

// 「詳細設定の変更」のメッセージの「はい」を押す
void CALLBACK unlock_timer(HWND, UINT, UINT_PTR id, DWORD) {
    HWND box = FindWindowW(L"#32770", tr("settings.unlock_title"));
    if (box && IsWindowVisible(box)) {
        KillTimer(nullptr, id);
        SendMessageW(box, WM_COMMAND, IDYES, 0);
    } else if (++g_dialog_waits > 100) {
        KillTimer(nullptr, id);
        problem(L"", L"測れません", L"「詳細設定の変更」のメッセージが表示されません");
    }
}

// 使い方.txt の「フレーム生成を使う場合」の手順と、元の設定に戻す手順
void frame_generation_settings() {
    const auto is = [](FrameTriggerMode mode, bool manual) {
        return g_settings_config.frame_trigger_mode == mode && g_settings_config.present_threshold_manual == manual &&
               (!manual || std::abs(g_settings_config.present_threshold_ms - 50.0) < 0.001);
    };
    const GuiConfig before = g_settings_config;
    const auto others_same = [&] {
        const GuiConfig& a = before; const GuiConfig& b = g_settings_config;
        return a.detection_preset == b.detection_preset && a.pacing_profile == b.pacing_profile && a.min_report_severity == b.min_report_severity &&
               a.spike_multiplier == b.spike_multiplier && a.min_spike_delta_ms == b.min_spike_delta_ms && a.enable_judder_detection == b.enable_judder_detection &&
               a.output_dir == b.output_dir && a.cooldown_ms == b.cooldown_ms;
    };
    expect(is(FrameTriggerMode::HYBRID, false), L"初めは「複合」と「自動」");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        HWND mode = find_control(dialog, SET_COMBO_TRIG_MODE), fps = find_control(dialog, SET_EDIT_TARGET_FPS);
        expect(!IsWindowEnabled(mode) && !IsWindowEnabled(fps), L"チェックマークを入れるまでは、検出方法と FPS 下限値を変更できない");
        g_dialog_waits = 0;
        const UINT_PTR timer = SetTimer(nullptr, 0, 30, unlock_timer);
        SendMessageW(find_control(dialog, SET_CHK_ADVANCED), BM_CLICK, 0, 0);
        KillTimer(nullptr, timer);
        expect(IsWindowEnabled(mode) && IsWindowEnabled(fps), L"「はい」を押すと、検出方法と FPS 下限値を変更できる");
        expect(window_text(fps) == tr("settings.auto"), L"FPS 下限値の初めの表示: " + window_text(fps));
        choose(dialog, SET_COMBO_TRIG_MODE, 2);
        expect(chosen_text(dialog, SET_COMBO_TRIG_MODE) == tr("settings.mode_static"), L"検出方法: " + chosen_text(dialog, SET_COMBO_TRIG_MODE));
        expect(IsWindowEnabled(fps) != FALSE, L"「FPS 下限値のみ」の時も、FPS 下限値を変更できる");
        SetWindowTextW(fps, L"20");
        measure(L"ja_11d_設定_フレーム生成", dialog);
        press(dialog, SET_BTN_SAVE);
    });
    expect(is(FrameTriggerMode::STATIC_ONLY, true) && others_same(), L"「FPS 下限値のみ」と「20」になり、ほかの設定は変わらない");
    expect(get_trigger_mode_text() == trf("detect.static_fps", { { "fps", 20 } }), L"右上の表示: " + get_trigger_mode_text());
    reload_settings();
    expect(is(FrameTriggerMode::STATIC_ONLY, true) && others_same(), L"起動し直しても、「FPS 下限値のみ」と「20」のまま");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        HWND fps = find_control(dialog, SET_EDIT_TARGET_FPS);
        expect(IsWindowEnabled(fps) && window_text(fps) == L"20", L"次に設定を開いた時の FPS 下限値: " + window_text(fps));
        choose(dialog, SET_COMBO_TRIG_MODE, 0);
        expect(chosen_text(dialog, SET_COMBO_TRIG_MODE) == tr("settings.mode_hybrid"), L"検出方法: " + chosen_text(dialog, SET_COMBO_TRIG_MODE));
        SetWindowTextW(fps, tr("settings.auto"));
        press(dialog, SET_BTN_SAVE);
    });
    expect(is(FrameTriggerMode::HYBRID, false) && others_same(), L"元の設定に戻る");
    reload_settings();
    expect(is(FrameTriggerMode::HYBRID, false) && others_same(), L"起動し直しても、元の設定のまま");
    g_advanced_unlocked = false;
    save_user_settings();
}

// 「AI 用にコピー」ボタン
void copy_for_ai_button() {
    const GuiConfig before = g_settings_config;
    const std::filesystem::path dir = g_dir / L"records for ai";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    g_settings_config.output_dir = dir.native();
    g_settings_config.pc_info_consent = PcInfoConsent::NO;
    const HWND button = g_h_btn_copy_ai;
    LatestRecording& in_memory = g_controller->latest_recording();
    in_memory.forget();

    std::wstring message; // 知らせの窓に表示した文
    const auto click = [&] {
        probe::copied_text().clear();
        probe::messages().clear();
        SendMessageW(button, BM_CLICK, 0, 0);
        message = probe::messages().empty() ? std::wstring() : probe::messages().back().text;
        expect(probe::messages().size() == (probe::copied_text().empty() ? 1u : 0u), L"コピーした時は、窓を開かない。コピーしない時は、理由を1回だけ表示する");
        expect(window_text(button) == tr(probe::copied_text().empty() ? "main.copy_ai" : "main.copied"), L"コピーした時だけ、ボタンの文を変える: " + window_text(button));
        SendMessageW(g_hwnd_main, WM_TIMER, reinterpret_cast<WPARAM>(button), 0); // 少したった時
        expect(window_text(button) == tr("main.copy_ai"), L"ボタンの文が元に戻る: " + window_text(button));
        std::wstring text = probe::copied_text();
        std::erase(text, L'\r');
        return text;
    };
    const auto save = [&](const wchar_t* name, size_t reports) {
        SessionBenchmark benchmark(10'000'000);
        SessionBundleWriter writer;
        expect(writer.open(dir / name, { { "target_process", "PathOfExileSteam.exe" } }), L"記録を書く");
        for (size_t i = 0; i < reports; ++i) {
            benchmark.ingest_report(make_report(i));
            writer.write_report(make_report(i));
        }
        writer.write_summary(benchmark.get_summary());
    };
    const auto from_file = [&](std::wstring_view info) { return make_ai_text(read_latest_recording(dir).recording, info); };

    // コピーできない時
    expect(IsWindowEnabled(button) != FALSE, L"記録がまだ無い時も押せる");
    expect(click().empty() && message == tr("copy_ai.no_recording"), L"記録がまだ無い時: " + message);
    g_settings_config.output_dir.clear();
    expect(click().empty() && message == tr("copy_ai.no_recording"), L"自動で保存しない設定で、記録がまだ無い時: " + message);
    g_settings_config.output_dir = dir.native();
    save(L"stutto_session_20261229_100000_1_0.jsonl", 0);
    const std::wstring started = ui::local_time(read_latest_recording(dir).recording.started_utc, ui::TimeStyle::DateTime).substr(0, 19);
    expect(click().empty() && started.size() == 19 && message == trf("copy_ai.nothing", { { "time", started } }), L"1件も無い記録の時: " + message);
    { std::ofstream(dir / L"stutto_session_20261229_110000_1_0.jsonl") << "?\n"; }
    expect(click().empty() && has(message, L"stutto_session_20261229_110000_1_0.jsonl") && !has(message, dir.native()), L"読み込めない時は、ファイルの名前だけを表示する: " + message);

    // 保存してある記録から(アプリを閉じて、もう一度起動した後)
    save(L"stutto_session_20261229_120000_1_0.jsonl", 40);
    const std::wstring saved = click();
    expect(!saved.empty() && saved == from_file(L""), L"保存してある、一番新しい記録をコピーする");
    { std::ofstream(dir / L"stutto_pc_info.txt", std::ios::binary) << "\xEF\xBB\xBF" "PC INFO IN THE FILE\r\nCPU: test\r\n"; }
    expect(click() == saved, L"PC の情報の保存に同意していない時は、入れない");
    g_settings_config.pc_info_consent = PcInfoConsent::YES;
    const std::wstring with_info = click();
    expect(with_info == from_file(L"PC INFO IN THE FILE\nCPU: test\n") && has(with_info, L"CPU: test"), L"同意した時は、保存してある PC の情報も入れる");
    g_settings_config.pc_info_consent = PcInfoConsent::NO;

    // 起動した後の記録(保存しない設定でもコピーできる)。記録中でも、停止した後でもコピーできる
    g_settings_config.output_dir.clear();
    SessionBenchmark& benchmark = *g_controller->get_session_benchmark();
    benchmark.retarget(0);
    in_memory.start();
    update_session_ui_state(GuiSessionState::RUNNING);
    expect(IsWindowEnabled(button) != FALSE, L"記録中も押せる");
    expect(click().empty() && !message.empty() && message != tr("copy_ai.no_recording"), L"記録中で、まだ1件も無い時: " + message);
    for (size_t i = 0; i < 20; ++i) in_memory.add(make_report(i), &benchmark);
    const std::wstring during = click();
    expect(has(during, utf8_to_wstring(benchmark.get_summary().to_markdown())), L"記録中は、その時の概要を入れる");
    benchmark.freeze_duration();
    in_memory.stop(benchmark.get_summary());
    update_session_ui_state(GuiSessionState::IDLE);
    const std::wstring stopped = click();
    benchmark.reset(); // 「記録の概要」の「リセット」
    expect(!stopped.empty() && click() == stopped, L"停止した後にリセットしても、停止した時の数をコピーする");
    g_settings_config.output_dir = dir.native();
    expect(click() == stopped, L"起動した後の記録がある時は、保存してある記録より先に使う");
    expect(IsWindowEnabled(g_h_btn_clear) == FALSE, L"一覧に何も無い時は、「消去」を押せない");
    add_record(0);
    update_session_ui_state(GuiSessionState::IDLE);
    SendMessageW(g_h_btn_clear, BM_CLICK, 0, 0);
    expect(click() == saved, L"「消去」の後は、保存してある記録をコピーする");
    clear_records();

    // マウスを乗せた時の説明
    const auto tip = [](HWND control) {
        NMTTDISPINFOW info{};
        info.hdr = { g_h_sev_tooltip, reinterpret_cast<UINT_PTR>(control), TTN_GETDISPINFOW };
        SendMessageW(g_hwnd_main, WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&info));
        return std::wstring(info.lpszText ? info.lpszText : L"");
    };
    expect(tip(button) == tr("tip.copy_ai"), L"「AI 用にコピー」の説明: " + tip(button));
    expect(tip(g_h_combo_sev_filter).starts_with(tr("tip.show")), L"「表示」の説明: " + tip(g_h_combo_sev_filter));
    g_settings_config = before;
}

// アプリの画面が手前の時に PrintScreen を押すと、切り取り画面を開くキー(Windows + Shift + S)を送るか
void print_screen_key() {
    static_assert(print_screen_setting_on(1, 19045) && !print_screen_setting_on(0, 26300));                       // Windows の設定の値がある時
    static_assert(print_screen_setting_on(std::nullopt, 22621) && !print_screen_setting_on(std::nullopt, 22000)); // 値が無い時は、Windows の初めの値

    const std::vector<probe::SentKey> snipping = {
        { VK_LWIN, false }, { VK_LSHIFT, false }, { 'S', false }, { 'S', true }, { VK_LSHIFT, true }, { VK_LWIN, true } };
    bool setting = true;      // Windows の設定
    DWORD clipboard = 100;    // クリップボードの中身が変わるたびに増える番号
    set_print_screen_pc_for_test({ [&setting] { return setting; }, [&clipboard] { return clipboard; } });
    const auto post = [](HWND hwnd, WPARAM key, UINT message = WM_KEYUP) { PostMessageW(hwnd, message, key, static_cast<LPARAM>(0xC0000001)); };
    // だれも受け取らなかった PrintScreen。Windows が画面全体をコピーした後に、離した時の知らせだけが届く
    const auto print_screen = [&](HWND hwnd, UINT message = WM_KEYUP) {
        ++clipboard;
        post(hwnd, VK_SNAPSHOT, message);
    };
    const auto sent = [] {
        pump();
        return std::exchange(probe::sent_keys(), {});
    };
    expect(sent().empty(), L"PrintScreen を押すまで、キーを送らない");

    // どの画面でも、1回押すと1回だけ送る
    print_screen(g_hwnd_main);
    expect(sent() == snipping, L"メイン画面で PrintScreen を押した時");
    print_screen(g_h_list_stutters);
    expect(sent() == snipping, L"メイン画面の一覧を選択している時");
    print_screen(g_hwnd_main, WM_SYSKEYUP);
    expect(sent() == snipping, L"どの部品も選択していない時");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        print_screen(find_control(dialog, SET_EDIT_AUTO_SAVE));
        expect(sent() == snipping, L"設定の画面で PrintScreen を押した時");
    });
    with_dialog(IDC_BTN_SESSION_SUMMARY, SUMMARY_CLASS, [&](HWND dialog) {
        print_screen(dialog);
        expect(sent() == snipping, L"記録の概要の画面で PrintScreen を押した時");
    });
    const size_t shown = with_notice({ [&](HWND notice) { // Windows 標準の小さな画面。その画面が自分でキーを受け取る
        print_screen(notice);
        PostMessageW(notice, TDM_CLICK_BUTTON, IDCANCEL, 0);
    } });
    expect(shown == 1 && sent() == snipping, L"保存先の案内で PrintScreen を押した時");

    ++clipboard; // 画面全体がコピーされた後、離すまでの間に、ほかの知らせが届いた時
    PostMessageW(g_hwnd_main, WM_NULL, 0, 0);
    expect(sent().empty(), L"コピーされただけでは、送らない");
    post(g_hwnd_main, VK_SNAPSHOT);
    expect(sent() == snipping, L"押している間に、ほかの知らせが届いた時");

    // 送らない時
    post(g_hwnd_main, VK_SNAPSHOT);
    expect(sent().empty(), L"ほかのソフトや Windows が PrintScreen を受け取った時(画面全体がコピーされない)は、送らない");
    print_screen(g_hwnd_main, WM_KEYDOWN);
    expect(sent().empty(), L"押した時の知らせでは、送らない(離した時と合わせて2回にならないように)");
    ++clipboard;
    post(g_hwnd_main, 'S');
    expect(sent().empty(), L"ほかのキーでは、送らない");
    Sleep(2100);
    post(g_hwnd_main, VK_SNAPSHOT);
    expect(sent().empty(), L"クリップボードの中身が変わってから時間がたっている時は、送らない");
    for (const int modifier : { VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN }) {
        const std::wstring name = L"(キーの番号 " + std::to_wstring(modifier) + L")";
        BYTE keys[256]{};
        keys[modifier] = 0x80;
        SetKeyboardState(keys);
        print_screen(g_hwnd_main);
        expect(sent().empty(), L"Ctrl・Alt・Shift・Windows キーと一緒に押した時は、送らない" + name);
        keys[modifier] = 0;
        SetKeyboardState(keys);
        post(g_hwnd_main, static_cast<WPARAM>(modifier));
        print_screen(g_hwnd_main);
        expect(sent().empty(), L"Alt などを少し先に離した時も、送らない" + name);
    }
    Sleep(300);
    print_screen(g_hwnd_main);
    expect(sent() == snipping, L"Alt などを離して時間がたった後は、送る");
    setting = false;
    print_screen(g_hwnd_main);
    expect(sent().empty(), L"Windows の設定で、切り取り画面を開かない事になっている時は、送らない");

    // この PC の本物の設定とクリップボードの番号(中身は変えない)
    set_print_screen_pc_for_test({});
    post(g_hwnd_main, VK_SNAPSHOT);
    expect(sent().empty(), L"本物のクリップボードの中身が変わっていない時は、送らない");
}

// ---------------------------------------------------------------------------------------------
// 起動できるのは1つだけ
// ---------------------------------------------------------------------------------------------

struct Started {
    StartedAs as{ StartedAs::FIRST };
    ULONGLONG ms{ 0 }; // 決まるまでの時間
};

// もう一度起動した時と同じ処理を、別のスレッドで動かす。その間、このアプリの画面はふつうに動かす
Started start_again(DWORD wait_ms, const std::wstring& settings = g_settings_file_path, const std::function<void()>& meanwhile = {}) {
    Started result;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread other([&] {
        const ULONGLONG from = GetTickCount64();
        const SingleInstance instance(settings, MAIN_WINDOW_CLASS, wait_ms);
        result = { instance.started_as(), GetTickCount64() - from };
        SetEvent(done);
    });
    if (meanwhile) meanwhile();
    while (MsgWaitForMultipleObjects(1, &done, FALSE, 5000, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) pump();
    other.join();
    CloseHandle(done);
    return result;
}

int count_main_windows() {
    int count = 0;
    for (HWND hwnd = nullptr; (hwnd = FindWindowExW(nullptr, hwnd, MAIN_WINDOW_CLASS, nullptr)) != nullptr;) ++count;
    return count;
}

void one_app_only() {
    const auto second = [](const Started& s) { return s.as == StartedAs::SECOND && s.ms < 1000; };
    const auto how = [](const Started& s) { return L"(答え " + std::to_wstring(static_cast<int>(s.as)) + L"、" + std::to_wstring(s.ms) + L" ミリ秒)"; };

    Started s = start_again(2000);
    expect(second(s) && IsWindowVisible(g_hwnd_main) && count_main_windows() == 1, L"もう一度起動した時は、2つ目の画面を開かない" + how(s));

    ShowWindow(g_hwnd_main, SW_MINIMIZE);
    pump();
    expect(IsIconic(g_hwnd_main) != FALSE, L"最小化する(テストの準備)");
    s = start_again(2000);
    expect(second(s) && !IsIconic(g_hwnd_main), L"最小化している時は、元に戻す" + how(s));

    // 小さな画面を開いている時は、その画面が手前になる(メイン画面は、その下で待っている)
    const auto in_front = [](HWND dialog) { return IsWindowVisible(dialog) && GetActiveWindow() == dialog; };
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        s = start_again(2000);
        expect(second(s) && in_front(dialog) && !IsWindowEnabled(g_hwnd_main), L"設定を開いている時は、設定の画面が手前になる" + how(s));
        ShowWindow(g_hwnd_main, SW_MINIMIZE);
        pump();
        s = start_again(2000);
        expect(second(s) && !IsIconic(g_hwnd_main) && in_front(dialog), L"設定を開いたまま最小化している時は、両方を元に戻す" + how(s));
        // 設定からさらに開いた画面(フォルダを選択する画面など)の代わり
        HWND inner = CreateWindowExW(0, L"STATIC", L"inner", WS_POPUP | WS_CAPTION | WS_VISIBLE, 0, 0, 200, 100, dialog, nullptr, nullptr, nullptr);
        EnableWindow(dialog, FALSE);
        SetActiveWindow(g_hwnd_main);
        s = start_again(2000);
        expect(second(s) && in_front(inner), L"設定からさらに開いた画面がある時は、その画面が手前になる" + how(s));
        EnableWindow(dialog, TRUE);
        DestroyWindow(inner);
    });
    const size_t shown = with_notice({ [&](HWND notice) {
        s = start_again(2000);
        expect(second(s) && in_front(notice), L"保存先の案内を開いている時は、案内が手前になる" + how(s));
        PostMessageW(notice, TDM_CLICK_BUTTON, IDCANCEL, 0);
    } });
    expect(shown == 1, L"保存先の案内は、1回だけ表示される");

    // 終了の途中(画面を消した後)は、手前に表示しない。目印が空くのを待つ
    ShowWindow(g_hwnd_main, SW_HIDE);
    s = start_again(400);
    expect(s.as == StartedAs::NO_REPLY && s.ms >= 400 && s.ms < 2000 && !IsWindowVisible(g_hwnd_main), L"画面を表示できない時は、待ってからあきらめる" + how(s));
    ShowWindow(g_hwnd_main, SW_SHOW);
    pump();

    // 前の方が終わった時は、ふつうに起動する
    const std::wstring other_file = g_settings_file_path + L".other";
    s = start_again(2000, other_file);
    expect(s.as == StartedAs::FIRST && s.ms < 200, L"別の設定ファイルを使う物は、別のアプリとして起動する" + how(s));
    {
        auto first = std::make_unique<SingleInstance>(other_file, MAIN_WINDOW_CLASS, 0);
        expect(first->started_as() == StartedAs::FIRST, L"1つ目は、そのまま起動する");
        ShowWindow(g_hwnd_main, SW_HIDE);
        s = start_again(3000, other_file, [&] { Sleep(500); first.reset(); });
        ShowWindow(g_hwnd_main, SW_SHOW);
        expect(s.as == StartedAs::FIRST && s.ms >= 400 && s.ms < 1500, L"終了した直後にもう一度起動した時は、前の方が終わるのを待って起動する" + how(s));
    }

    // 元の Stuttometer の画面は、同じ種類の名前で、知らせを知らない。間違えて手前に表示しない
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(L"comctl32.dll"); // 持ち主が違えば、同じ名前を使える
    wc.lpszClassName = MAIN_WINDOW_CLASS;
    RegisterClassExW(&wc);
    HWND original = CreateWindowExW(WS_EX_NOACTIVATE, MAIN_WINDOW_CLASS, L"Stuttometer", WS_POPUP | WS_VISIBLE, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
    expect(original && count_main_windows() == 2, L"元の Stuttometer の代わりの画面(テストの準備)");
    ShowWindow(g_hwnd_main, SW_MINIMIZE);
    s = start_again(2000);
    expect(second(s) && !IsIconic(g_hwnd_main), L"元の Stuttometer も起動している時は、日本語版の画面を手前にする" + how(s));
    ShowWindow(g_hwnd_main, SW_HIDE);
    s = start_again(300);
    expect(s.as == StartedAs::NO_REPLY, L"元の Stuttometer の画面だけの時は、手前に表示した事にしない" + how(s));
    ShowWindow(g_hwnd_main, SW_SHOW);
    DestroyWindow(original);
    UnregisterClassW(MAIN_WINDOW_CLASS, wc.hInstance);
    pump();
}

void behaviour() {
    // 初めて起動した時の設定
    expect(i18n::current_language().id == "ja", L"初めは日本語");
    expect(g_settings_config.ui_scale == 1.25, L"初めは 125%");
    expect(g_settings_config.auto_save_mode == AutoSaveMode::SESSION_BUNDLE, L"初めは記録1回ごとに1つのファイル");
    expect(!g_settings_config.output_dir.empty() && g_settings_config.output_dir == resolve_default_reports_dir(), L"初めから自動保存");
    const std::wstring default_dir = resolve_default_reports_dir();
    expect(default_dir == (g_dir / L"documents" / L"Stuttometer").native(), L"初めの保存先は「ドキュメント」の「Stuttometer」フォルダ: " + default_dir);
    expect(!std::filesystem::exists(default_dir), L"起動しただけでは、保存先のフォルダを作らない");
    save_folder();
    copy_for_ai_button(); // 起動した後に PC の情報をまだ調べていない時を確かめるので、同意の画面より前
    pc_info_question();
    network_settings();
    frame_generation_settings();
    print_screen_key();
    one_app_only();
    std::wstring top = detail_text();
    top.erase(0, top.find_first_not_of(L" \r\n"));
    expect(top.starts_with(tr("detail.none_title")), L"記録が無い時は、カクつきの詳細の一番上に、何が表示される欄かを書く: " + top.substr(0, 60));

    // 何も変えずに保存しても、保存先は変わらない(欄は空のまま)
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        expect(window_text(find_control(dialog, SET_EDIT_AUTO_SAVE)).empty(), L"初めの保存先の時は、欄は空");
        press(dialog, SET_BTN_SAVE);
    });
    expect(g_settings_config.output_dir == default_dir, L"空のまま保存した時は、初めの保存先になる");
    expect(settings_file().find("\"language\": \"ja\"") != std::string::npos, L"設定ファイルに言語を書く");

    // 保存先を入力した時
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        SetWindowTextW(find_control(dialog, SET_EDIT_AUTO_SAVE), L"D:\\stuttometer-test\\");
        press(dialog, SET_BTN_SAVE);
    });
    expect(g_settings_config.output_dir == L"D:\\stuttometer-test", L"入力した保存先になる: " + g_settings_config.output_dir);
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        expect(window_text(find_control(dialog, SET_EDIT_AUTO_SAVE)) == L"D:\\stuttometer-test", L"入力した保存先を表示する");
        // デフォルト値に戻す。言語は変わらない
        choose(dialog, SET_COMBO_UI_SCALE, 0);
        press(dialog, SET_BTN_RESET);
        press(dialog, SET_BTN_SAVE);
    });
    expect(g_settings_config.output_dir == default_dir, L"デフォルト値に戻すと、初めの保存先になる: " + g_settings_config.output_dir);
    expect(g_settings_config.ui_scale == 1.25, L"デフォルト値に戻すと、125% になる");
    expect(g_settings_config.auto_save_mode == AutoSaveMode::SESSION_BUNDLE, L"デフォルト値に戻すと、記録1回ごとになる");
    expect(i18n::current_language().id == "ja", L"デフォルト値に戻しても、言語は変わらない");

    // 1ファイルの最大サイズと、保持するファイル数
    const auto sizes = [](uint32_t max_file_mb, uint32_t keep_files, uint32_t keep_reports) {
        const GuiConfig& c = g_settings_config;
        return c.auto_save_max_file_mb == max_file_mb && c.auto_save_keep_files == keep_files && c.auto_save_keep_reports == keep_reports;
    };
    expect(sizes(25, 20, 100), L"初めは 25 MB・20個・100件");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        HWND max_file = find_control(dialog, SET_COMBO_MAX_FILE);
        HWND keep = find_control(dialog, SET_COMBO_KEEP);
        expect(chosen_text(dialog, SET_COMBO_MAX_FILE) == L"25 MB", L"最大サイズの欄: " + chosen_text(dialog, SET_COMBO_MAX_FILE));
        expect(chosen_text(dialog, SET_COMBO_KEEP) == L"20ファイル(合計 500 MB まで)", L"保持するファイル数の欄: " + chosen_text(dialog, SET_COMBO_KEEP));
        choose(dialog, SET_COMBO_MAX_FILE, 2);
        expect(chosen_text(dialog, SET_COMBO_KEEP) == L"20ファイル(合計 1 GB まで)", L"最大サイズを変更すると、合計も変わる: " + chosen_text(dialog, SET_COMBO_KEEP));
        choose(dialog, SET_COMBO_KEEP, 2);
        choose(dialog, SET_COMBO_SAVE_UNIT, 0);
        expect(!IsWindowEnabled(max_file) && IsWindowEnabled(keep), L"1件ごとの時は、最大サイズを選択できない");
        expect(chosen_text(dialog, SET_COMBO_KEEP) == L"100回分", L"1件ごとの時の、保持するファイル数の欄: " + chosen_text(dialog, SET_COMBO_KEEP));
        choose(dialog, SET_COMBO_KEEP, 4);
        choose(dialog, SET_COMBO_SAVE_UNIT, 1);
        expect(IsWindowEnabled(max_file) != FALSE, L"記録1回ごとに戻すと、最大サイズを選択できる");
        expect(chosen_text(dialog, SET_COMBO_KEEP) == L"50ファイル(合計 2.5 GB まで)", L"記録1回ごとに戻した時の、保持するファイル数の欄: " + chosen_text(dialog, SET_COMBO_KEEP));
        SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0);
        expect(!IsWindowEnabled(max_file) && !IsWindowEnabled(keep), L"自動で保存しない時は、どちらも選択できない");
        SendMessageW(find_control(dialog, SET_CHK_AUTO_SAVE), BM_CLICK, 0, 0);
        expect(IsWindowEnabled(max_file) && IsWindowEnabled(keep), L"自動で保存する時は、どちらも選択できる");
        press(dialog, SET_BTN_SAVE);
    });
    expect(sizes(50, 50, 200), L"選択した値になる");
    g_settings_config = GuiConfig{};
    load_user_settings();
    expect(sizes(50, 50, 200), L"設定ファイルから、選択した値を読み込む");
    const nlohmann::json record_settings = serialize_gui_settings_to_json(g_settings_config, g_hotkey_vk, g_hotkey_mods, true, false);
    expect(!record_settings.contains("auto_save_max_file_mb") && !record_settings.contains("auto_save_keep_files"), L"記録の中の設定の写しには入れない");
    // 設定ファイルを手で書き換えた時は、一番近い選択肢にする。読めない値は使わない
    {
        nlohmann::json j = nlohmann::json::parse(settings_file());
        j["auto_save_max_file_mb"] = 33;
        j["auto_save_keep_files"] = -5;
        j["auto_save_keep_reports"] = "many";
        std::ofstream(g_settings_file_path) << j.dump(2);
    }
    g_settings_config = GuiConfig{};
    load_user_settings();
    expect(sizes(25, 10, 100), L"手で書き換えた値は、一番近い選択肢になる");
    with_dialog(IDC_BTN_SETTINGS, SETTINGS_CLASS, [&](HWND dialog) {
        choose(dialog, SET_COMBO_MAX_FILE, 5);
        choose(dialog, SET_COMBO_KEEP, 5);
        expect(chosen_text(dialog, SET_COMBO_KEEP) == L"500ファイル(合計 250 GB まで)", L"一番大きい時の、保持するファイル数の欄: " + chosen_text(dialog, SET_COMBO_KEEP));
        press(dialog, SET_BTN_RESET);
        expect(chosen_text(dialog, SET_COMBO_KEEP) == L"20ファイル(合計 500 MB まで)", L"デフォルト値に戻した時の、保持するファイル数の欄: " + chosen_text(dialog, SET_COMBO_KEEP));
        press(dialog, SET_BTN_SAVE);
    });
    expect(sizes(25, 20, 100), L"デフォルト値に戻すと、25 MB・20個・100件になる");
}

// 案内の写し(言葉ごと)。長い保存先・注意がある時も
void notice_pictures(const std::wstring& lang) {
    const GuiConfig before = g_settings_config;
    notice_picture(lang + L"_20_保存先の案内");
    g_settings_config.output_dir = (g_dir / L"とても長い名前のフォルダ" / L"OneDrive - Hanzoh Games Test Company" / L"ドキュメント" / L"ゲームの記録" / L"Stuttometer の記録を保存するフォルダ").native();
    probe::set_footer(tr("notice.synced"));
    notice_picture(lang + L"_20c_保存先の案内_同期されている時");
    probe::set_footer(nullptr);
    g_settings_config = before;
    g_hide_save_notice = true;
    g_settings_config.pc_info_consent = PcInfoConsent::NOT_ASKED;
    notice_picture(lang + L"_21_同意の画面");
    g_hide_save_notice = false;
    refuse_pc_info();
}

// 全部を続けて動かすと1分近くかかるので、3つに分けて、別々のフォルダで同時に動かせる
void run_parts() {
    const auto wanted = [](std::wstring_view part) { return g_part.empty() || g_part == part; };
    if (wanted(L"actions")) {
        check_target_list(L"ja_00_起動した直後");
        behaviour();
        measure(L"ja_00b_設定を保存した直後", g_hwnd_main);
    } else {
        refuse_pc_info();
    }
    for (const std::string id : { "ja", "en" }) {
        const std::wstring lang = utf8_to_wstring(id);
        if (!wanted(lang)) continue;
        say(L"■ 言語: " + lang);
        if (i18n::current_language().id != id) switch_language(id);
        main_screens(lang);
        settings_screens(lang);
        summary_screens(lang);
        toast_screens(lang);
        image_screens(lang);
        notice_pictures(lang);
    }

    if (!wanted(L"en")) return;
    // 英語から日本語に、その場で変更した時に、前の言語が残らないか
    main_screens(L"en");
    switch_language("ja");
    expect(window_text(g_h_btn_start) == tr("main.start"), L"ボタンの文");
    measure(L"ja_19_言語を変更した直後", g_hwnd_main);
    for (const auto& d : probe::drawn()) {
        for (const char* key : { "status.idle_done", "metrics.line_audio", "main.start", "main.settings", "list.col_time" }) {
            i18n::set_language("en");
            const std::wstring english = tr(key);
            i18n::set_language("ja");
            expect(d.text != english, L"英語が残っている: " + d.text);
        }
    }
    small_display(L"ja");
}

// 保存先のフォルダを選択する画面。Windows の物なので、いつもの検査では開かない
void CALLBACK picker_timer(HWND, UINT, UINT_PTR id, DWORD) {
    HWND dialog = FindWindowW(L"#32770", tr("settings.save_dir_pick"));
    if (!dialog && ++g_dialog_waits < 5) return;
    KillTimer(nullptr, id);
    expect(dialog != nullptr, L"フォルダを選択する画面が表示される");
    if (!dialog) return;
    EnumChildWindows(dialog, [](HWND child, LPARAM) -> BOOL {
        const std::wstring text = window_text(child);
        if (!text.empty() && IsWindowVisible(child)) say(L"  " + text);
        return TRUE;
    }, 0);
    save_window(dialog, L"フォルダを選択する画面", PW_RENDERFULLCONTENT);
    PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
}

void real_picker() {
    g_dialog_waits = 0;
    SetTimer(nullptr, 0, 3000, picker_timer);
    expect(pick_save_dir(g_hwnd_main, {}).empty(), L"フォルダを選択する画面を閉じた時は、何も選択しない");
}

void CALLBACK run_timer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    if (g_part == L"picker") {
        real_picker();
        g_controller.reset();
        DestroyWindow(g_hwnd_main);
        return;
    }
    try {
        run_parts();
    } catch (const std::exception& e) {
        problem(L"", L"止まりました", utf8_to_wstring(e.what()));
    }
    g_controller.reset(); // 対象の一覧を調べる処理を先に終わらせる
    DestroyWindow(g_hwnd_main);
}

// 初めて起動した時は、保存先の案内が表示される。開始/停止キーで閉じてから、テストを始める
void CALLBACK start_timer(HWND, UINT, UINT_PTR id, DWORD) {
    if (HWND notice = find_notice()) {
        save_window(notice, L"ja_00_初めて起動した時の案内");
        SendMessageW(g_hwnd_main, WM_HOTKEY, 0, 0); // 番号の違うキーなので、記録は始まらない
    } else if (++g_dialog_waits <= 50) {
        return;
    }
    KillTimer(nullptr, id);
    SetTimer(nullptr, 0, 200, run_timer);
}

} // namespace

int run_screens(const std::filesystem::path& dir, std::wstring part) {
    g_dir = dir;
    g_part = std::move(part);
    if (_wfopen_s(&g_out, (dir / L"result.txt").c_str(), L"wb") != 0 || !g_out) return 3;
    const auto app_data = dir / L"appdata";
    std::filesystem::remove_all(app_data);
    std::filesystem::create_directories(app_data);
    probe::set_app_data(app_data.native());
    const auto documents = dir / L"documents"; // 本物の「ドキュメント」には触らない
    std::filesystem::remove_all(documents);
    std::filesystem::create_directories(documents);
    probe::set_documents(documents.native());

    say(L"作り物の記録: " + std::to_wstring(test::scenario_reports().size()) + L"件");
    SetTimer(nullptr, 0, 200, start_timer);
    const int rc = stuttometer_gui_entry(GetModuleHandleW(nullptr), nullptr, nullptr, SW_SHOWNORMAL);
    say(L"調べた文: " + std::to_wstring(g_checked_texts) + L"、調べた部品と動き: " + std::to_wstring(g_checked_controls) +
        L"、問題: " + std::to_wstring(g_reported.size()) + L"種類(" + std::to_wstring(g_problems) + L"回)、終わりの番号: " + std::to_wstring(rc));
    std::fclose(g_out);
    return g_problems == 0 ? 0 : 1;
}

} // namespace stuttometer::gui

// 使い方: test_screens <結果を入れるフォルダ> [actions か ja か en か picker。書かない時は、picker のほかの全部]
int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    return stuttometer::gui::run_screens(argv[1], argc > 2 ? argv[2] : L"");
}
