#pragma once

// 窓が画面に収まらない時に、縦と横のスクロールで、全部を見られるようにする部品。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 使い方:
// - 窓の大きさは fit_window_size で決める(収まらない時は、画面の大きさまで縮める)。
// - WM_SIZE と、倍率を変更した後に、scroll_view_set_content で中身の大きさを伝える。
// - 部品は place_child で置く。描く時は、中身の全体を描いてから、今の位置の分だけずらして写す。

#include <windows.h>

namespace stuttometer::gui {

struct ScrollState {
    int width{0};  // 中身の幅(窓の方が広い時は、窓の幅)
    int height{0}; // 中身の高さ(窓の方が高い時は、窓の高さ)
    int x{0};      // 左から、どれだけ動かしたか
    int y{0};      // 上から、どれだけ動かしたか
};

// 中身が入る、窓の外側の大きさ。画面に収まらない時は、スクロールの棒の分を足して、画面の大きさまで縮める。
[[nodiscard]] SIZE fit_window_size(int content_w, int content_h, DWORD style, DWORD ex_style, UINT dpi, const RECT& work_area) noexcept;

// この窓がある画面の、タスクバーを除いた範囲
[[nodiscard]] RECT work_area_of(HWND hwnd) noexcept;

// 中身の大きさを伝える。棒が要る時だけ付け、今の位置を、動かせる範囲に直す。
void scroll_view_set_content(HWND hwnd, int content_w, int content_h) noexcept;

[[nodiscard]] ScrollState scroll_view_state(HWND hwnd) noexcept;

// 棒・マウスのホイールの操作を処理する。処理した時は true。
bool scroll_view_on_message(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept;

// キーボードで選択した部品が見えない時に、見える所まで動かす(root は、部品を入れている窓)
void scroll_view_reveal(HWND root, HWND child) noexcept;

// 中身の中の位置で、部品を置く
void place_child(HWND parent, HWND child, int x, int y, int w, int h) noexcept;

// 窓が無くなる時に呼ぶ
void scroll_view_forget(HWND hwnd) noexcept;

// 検査用: 画面の大きさを、決めた値だと思わせる(空の時は、本物の画面の大きさ)
void set_work_area_for_test(const RECT& rc) noexcept;

} // namespace stuttometer::gui
