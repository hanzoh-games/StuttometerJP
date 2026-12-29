#pragma once

// アプリの画面が手前の時も、PrintScreen キーで Windows の切り取り画面を開く。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 切り取り画面は、エクスプローラーが PrintScreen を受け取って開く。ところが、管理者の許可で動くアプリの画面が手前の時、
// Windows は、単独のキーを権限の低いプログラムに届けない(Ctrl・Alt・Windows キーと組み合わせたキーは届ける)。
// だれも受け取らなかった PrintScreen では、Windows が画面全体をクリップボードにコピーする。
// そこで、PrintScreen が離された時に、そのコピーが行われていたら、代わりに Windows + Shift + S を送る。
// ほかの画面キャプチャのソフトや Windows が受け取った時は、コピーが行われないので、何もしない。

#include <windows.h>

#include <functional>
#include <optional>

namespace stuttometer::gui {

// Windows の設定の値から、PrintScreen で切り取り画面を開く事になっているかを決める。
// 値が無い時は、Windows の初めの値とみなす(Windows 11 の 22H2 からは、初めから開く)。
[[nodiscard]] constexpr bool print_screen_setting_on(std::optional<DWORD> value, DWORD windows_build) noexcept {
    return value ? *value != 0 : windows_build >= 22621;
}

// 画面を表示するスレッドで呼ぶ。そのスレッドの全部の画面(設定・保存先の案内・Windows 標準の小さな画面も)に効く。
void watch_print_screen() noexcept;
void unwatch_print_screen() noexcept;

// 調べる相手。空の時は、この PC を調べる。画面のテストでは、作り物に替える
struct PrintScreenPc {
    std::function<bool()> setting_on;        // Windows の設定で、PrintScreen で切り取り画面を開く事になっているか
    std::function<DWORD()> clipboard_number; // クリップボードの中身が変わるたびに増える番号
};
void set_print_screen_pc_for_test(PrintScreenPc pc);

} // namespace stuttometer::gui
