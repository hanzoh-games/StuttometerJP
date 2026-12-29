#pragma once

// 起動した時に表示する、記録の保存先の案内と、PC とゲームの設定の情報を保存してよいかを聞く画面。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include <windows.h>

#include <functional>
#include <string>

namespace stuttometer::gui {

constexpr UINT WM_STUTTO_SAVE_NOTICE = WM_USER + 108; // メインの画面を表示した後に、案内と、情報を保存してよいかを聞く画面を表示する

// 保存先の案内を表示する設定か。自動で保存しない時と、「次回から表示しない」にチェックマークを入れた後は表示しない。
[[nodiscard]] bool save_notice_wanted();

// PC とゲームの設定の情報を保存してよいかを、まだ聞いていないか。自動で保存しない時は聞かない。
[[nodiscard]] bool pc_info_question_wanted();

// 起動した時の2つの画面を、要る物だけ順番に表示して、閉じるまで待つ。
// 保存先を変更した時と、情報の保存を「保存する」にした時は、設定ファイルに保存してから、それぞれの関数を呼ぶ。
// 開始/停止キーで閉じた時は、残りの画面を表示しない。答えていない質問は、次に起動した時にもう一度聞く。
void show_start_notices(HWND owner, const std::function<void()>& on_dir_changed, const std::function<void()>& on_pc_info_allowed);

// 開始/停止キーを押した時に、案内と聞く画面を閉じる。フォルダを選択する画面を表示している間は、閉じずに false を返す。
[[nodiscard]] bool close_save_notice();

// 保存先のフォルダを選択する Windows 標準の画面。選択しなかった時は空。
// current は今の保存先(空 = 初めの保存先。この時は、Windows のドライブの一番上から表示する)。
[[nodiscard]] std::wstring pick_save_dir(HWND owner, const std::wstring& current);

// 画面のテストで、フォルダを選択する画面の代わりに使う
void set_save_dir_picker_for_test(std::function<std::wstring(HWND, const std::wstring&)> picker);

} // namespace stuttometer::gui
