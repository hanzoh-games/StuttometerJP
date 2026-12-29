#pragma once

// 画面に表示する文を、プログラムの外のファイル(lang/<記号>.json)から読み込む層。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// - プログラムの中には文を書かず、名前(例 "main.start")で呼ぶ。
// - 日本語(ja)と英語(en)は exe の中にも入れてある。exe の隣の lang フォルダに
//   同じ記号のファイルがあれば、そちらの文を優先する。
// - 文の中の {ms} のような印に、数字や名前を入れる。訳の文を書式の型
//   (printf の %d など)として使わないので、訳の誤りで停止する事は無い。

#include <concepts>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace stuttometer::i18n {

struct LanguageInfo {
    std::string  id;               // 記号("ja" など。ファイルの名前と同じ)
    std::wstring name;             // 選択の欄に表示する名前(「日本語」など)
    std::wstring font{L"Segoe UI"}; // 画面の文字の形
    int          font_px{14};      // 画面の文字の大きさ(倍率 100% の時)
    int          small_font_px{12};    // 小さい太字の大きさ(倍率 100% の時)
    std::wstring detail_font{L"Segoe UI"}; // 詳細の欄の文字の形
    int          detail_font_px{17};   // 詳細の欄の文字の大きさ(倍率 100% の時)
    int          detail_tab_px{140};   // 詳細の欄で、値を書き始める位置(見出しの頭から。倍率 100% の時)
    std::wstring sentence_separator;   // 文と文の間に入れる物(英語は空白、日本語は無し)
    std::wstring list_separator{L", "}; // 言葉を並べる時に、間に入れる物
};

// 印に入れる値
struct Arg {
    std::string_view name;
    std::wstring     value;

    Arg(std::string_view n, std::wstring v) : name(n), value(std::move(v)) {}
    Arg(std::string_view n, std::wstring_view v) : name(n), value(v) {}
    Arg(std::string_view n, const wchar_t* v) : name(n), value(v ? v : L"") {}
    Arg(std::string_view n, std::string_view utf8);
    Arg(std::string_view n, const std::string& utf8) : Arg(n, std::string_view(utf8)) {}
    Arg(std::string_view n, const char* utf8) : Arg(n, std::string_view(utf8 ? utf8 : "")) {}
    template <std::integral I>
    Arg(std::string_view n, I v) : name(n), value(std::to_wstring(v)) {}
    Arg(std::string_view n, double v, int decimals);
};

// 数字を文字にする(小数点は、どの言語でも「.」)
[[nodiscard]] std::wstring number(double value, int decimals);

// 選択中の言語の文。戻り値は、プログラムが終わるまで有効(言語を変更しても消えない)。
[[nodiscard]] const wchar_t* text(std::string_view key) noexcept;

// 文の中の印に値を入れる
[[nodiscard]] std::wstring format(std::string_view key, std::initializer_list<Arg> args);

// プログラムの奥(原因を調べる所)が作った英語の文を、選択中の言語の文に置き換える。
// 名前が group で始まる英語の文を型として照合する。当てはまらない時は、英語のまま返す。
[[nodiscard]] std::wstring generated(std::string_view group, std::string_view english_utf8);

// 照合できたか(検査用)
[[nodiscard]] bool generated_matches(std::string_view group, std::string_view english_utf8);

// 使える言語の一覧(exe の中の物と、lang フォルダの物)
[[nodiscard]] std::vector<LanguageInfo> available_languages();

[[nodiscard]] const LanguageInfo& current_language() noexcept;

// 言語を選択する。使えない記号の時は、変更せずに false を返す。
bool set_language(std::string_view id);

// 言語を変更した回数。画面の側で、文字の形を作り直す時期を知るために使う。
[[nodiscard]] uint32_t generation() noexcept;

// 読み込めなかったファイル・使えなかった文の知らせ(取り出すと空になる)
[[nodiscard]] std::vector<std::wstring> take_messages();

// 言語ファイルを探す場所(初めは exe の隣の lang フォルダ。検査の時だけ変更する)
void set_language_directory(const std::filesystem::path& dir);

// 名前の一覧(検査用)
[[nodiscard]] std::vector<std::string> all_keys();

} // namespace stuttometer::i18n

namespace stuttometer {
// 画面のプログラムから使う短い名前
[[nodiscard]] inline const wchar_t* tr(std::string_view key) noexcept { return i18n::text(key); }
[[nodiscard]] inline std::wstring trf(std::string_view key, std::initializer_list<i18n::Arg> args) {
    return i18n::format(key, args);
}
} // namespace stuttometer
