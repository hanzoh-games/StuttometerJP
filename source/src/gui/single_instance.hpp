#pragma once

// アプリを1つだけ起動する。もう一度起動した時は、先に起動した方の画面を手前に表示して、後から起動した方は終了する。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include <windows.h>

#include <string>

namespace stuttometer::gui {

enum class StartedAs {
    FIRST,    // ほかに起動していない。このまま起動する
    SECOND,   // 先に起動した方の画面を、手前に表示した。このアプリは終了する
    NO_REPLY, // 先に起動した方が残っているのに、画面を表示できない
};

class SingleInstance {
public:
    // settings_file: 設定ファイルの場所。同じ設定ファイルを使う物を、同じアプリとみなす
    // window_class:  メイン画面の種類の名前
    // wait_ms:       先に起動した方が、起動か終了の途中の時に、待つ時間
    SingleInstance(const std::wstring& settings_file, const wchar_t* window_class, DWORD wait_ms = 10'000);
    ~SingleInstance();
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    [[nodiscard]] StartedAs started_as() const noexcept { return started_as_; }

private:
    HANDLE mark_ = nullptr; // 起動している間だけ持つ目印
    StartedAs started_as_ = StartedAs::FIRST;
};

// 後から起動した方が、先に起動した方のメイン画面に送る知らせの番号。メイン画面は、show_in_front の答えを返す
[[nodiscard]] UINT show_in_front_message() noexcept;

// メイン画面を手前に表示して、1 を返す。設定などの小さな画面を開いている時は、その画面を手前にする。
// 起動か終了の途中で、メイン画面を表示していない時は、何もせずに 0 を返す
LRESULT show_in_front(HWND main_window) noexcept;

} // namespace stuttometer::gui
