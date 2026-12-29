// 画面に表示する文を、言語ファイル(lang/*.json)から読み込む。説明は i18n.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/i18n.hpp"
#include "stuttometer/privilege_utils.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace stuttometer::i18n {

namespace embedded {
struct Entry { const char* id; const unsigned char* data; std::size_t size; };
extern const Entry entries[];
extern const std::size_t entry_count;
} // namespace embedded

namespace {

constexpr std::size_t MAX_FILE_BYTES = 4u * 1024u * 1024u;

struct KeyHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
};
using TextMap = std::unordered_map<std::string, std::wstring, KeyHash, std::equal_to<>>;

// 1つの言語ファイルの中身(まだ、ほかのファイルと合わせていない)
struct Source {
    LanguageInfo info;
    std::vector<std::pair<std::string, std::string>> texts; // 名前 → 文(UTF-8)
};

// 照合に使う型。文字の部分と印が交互に並ぶ(literals の数 = names の数 + 1)
struct Pattern {
    std::string key;
    std::vector<std::string> literals;
    std::vector<std::string> names;
    std::size_t literal_len{0};
};

struct Table {
    LanguageInfo info;
    TextMap texts;
};

// 印の名前は、半角の小文字・数字・「_」だけ。それ以外を囲んだ { } は、ただの文字として表示する。
bool is_placeholder_name(std::string_view s) noexcept {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

std::vector<std::string> placeholder_names(std::string_view s) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while ((pos = s.find('{', pos)) != std::string_view::npos) {
        const std::size_t end = s.find('}', pos);
        if (end == std::string_view::npos) break;
        const std::string_view name = s.substr(pos + 1, end - pos - 1);
        if (is_placeholder_name(name)) out.emplace_back(name);
        pos = end + 1;
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// 訳の中の印が、英語と合っているか。短い説明(short.)は、使わない印を省いてよい。
bool marks_ok(std::string_view key, std::string_view english, std::string_view translated) {
    const auto en = placeholder_names(english);
    const auto tr = placeholder_names(translated);
    if (key.substr(0, 6) == "short.") return std::includes(en.begin(), en.end(), tr.begin(), tr.end());
    return en == tr;
}

Pattern compile_pattern(const std::string& key, std::string_view english) {
    Pattern p;
    p.key = key;
    std::size_t pos = 0;
    while (true) {
        const std::size_t open = english.find('{', pos);
        const std::size_t close = (open == std::string_view::npos) ? std::string_view::npos : english.find('}', open);
        if (close == std::string_view::npos) {
            p.literals.emplace_back(english.substr(pos));
            break;
        }
        p.literals.emplace_back(english.substr(pos, open - pos));
        p.names.emplace_back(english.substr(open + 1, close - open - 1));
        pos = close + 1;
    }
    for (const auto& l : p.literals) p.literal_len += l.size();
    return p;
}

bool match_piece(const Pattern& p, std::string_view s, std::size_t pos, std::size_t i,
                 std::vector<std::string_view>& caps, std::size_t& end, int& budget) {
    if (--budget < 0) return false;
    const std::string& lit = p.literals[i];
    if (s.substr(pos, lit.size()) != lit) return false;
    pos += lit.size();
    if (i == p.names.size()) {
        end = pos;
        return true;
    }
    const std::string& next = p.literals[i + 1];
    if (next.empty()) {
        // 型の終わりが印の時は、残り全部を入れる
        if (i + 1 != p.names.size()) return false;
        caps[i] = s.substr(pos);
        end = s.size();
        return true;
    }
    for (std::size_t q = s.find(next, pos); q != std::string_view::npos; q = s.find(next, q + 1)) {
        caps[i] = s.substr(pos, q - pos);
        if (match_piece(p, s, q, i + 1, caps, end, budget)) return true;
        if (budget < 0) return false;
    }
    return false;
}

// 書き間違いの場所(行と、その行の何文字目か)。訳は word.lang_syntax・word.lang_encoding
std::string describe_parse_error(std::string_view bytes, const nlohmann::json::parse_error& ex) {
    const std::size_t at = std::min(ex.byte > 0 ? ex.byte - 1 : 0, bytes.size());
    std::size_t line = 1;
    std::size_t column = 1;
    for (std::size_t i = 0; i < at; ++i) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c == '\n') {
            ++line;
            column = 1;
        } else if ((c & 0xC0) != 0x80) {
            ++column; // UTF-8 の2バイト目からは数えない
        }
    }
    if (std::string_view(ex.what()).find("UTF-8") != std::string_view::npos) return "not UTF-8 at line " + std::to_string(line);
    return "mistake near line " + std::to_string(line) + ", column " + std::to_string(column);
}

std::optional<Source> parse_source(std::string_view id, std::string_view bytes, std::string* error) {
    try {
        if (bytes.size() >= 3 && bytes.substr(0, 3) == "\xEF\xBB\xBF") bytes.remove_prefix(3);
        if (bytes.size() >= 2 && (bytes.substr(0, 2) == "\xFF\xFE" || bytes.substr(0, 2) == "\xFE\xFF")) {
            if (error) *error = "not UTF-8 at line 1"; // UTF-16 で保存したファイル
            return std::nullopt;
        }
        const auto j = nlohmann::ordered_json::parse(bytes.begin(), bytes.end());
        if (!j.is_object()) {
            if (error) *error = "not enclosed in braces";
            return std::nullopt;
        }
        Source src;
        src.info.id = std::string(id);
        src.info.name = utf8_to_utf16(id);
        if (const auto it = j.find("_language"); it != j.end() && it->is_object()) {
            auto get = [&](const char* key, std::wstring& out) {
                if (const auto f = it->find(key); f != it->end() && f->is_string()) {
                    out = utf8_to_utf16(f->get<std::string>());
                }
            };
            auto get_int = [&](const char* key, int lo, int hi, int& out) {
                if (const auto f = it->find(key); f != it->end() && f->is_number_integer()) {
                    out = std::clamp(f->get<int>(), lo, hi);
                }
            };
            get("name", src.info.name);
            get("font", src.info.font);
            get("detail_font", src.info.detail_font);
            get("sentence_separator", src.info.sentence_separator);
            get("list_separator", src.info.list_separator);
            get_int("font_px", 8, 32, src.info.font_px);
            get_int("small_font_px", 8, 32, src.info.small_font_px);
            get_int("detail_font_px", 8, 32, src.info.detail_font_px);
            get_int("detail_tab_px", 40, 400, src.info.detail_tab_px);
        }
        for (const auto& [key, value] : j.items()) {
            if (key.empty() || key.front() == '_' || !value.is_string()) continue;
            src.texts.emplace_back(key, value.get<std::string>());
        }
        return src;
    } catch (const nlohmann::json::parse_error& ex) {
        if (error) *error = describe_parse_error(bytes, ex);
        return std::nullopt;
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return std::nullopt;
    } catch (...) {
        if (error) *error = "unknown error";
        return std::nullopt;
    }
}

// 理由などの短い言葉を、選択した言語にする
std::wstring translate_word(const Table& table, std::string_view word);

class Store {
public:
    Store() {
        for (std::size_t i = 0; i < embedded::entry_count; ++i) {
            const auto& e = embedded::entries[i];
            auto src = parse_source(e.id, { reinterpret_cast<const char*>(e.data), e.size }, nullptr);
            if (src) builtin_.push_back(std::move(*src));
        }
        for (const auto& s : builtin_) {
            if (s.info.id != "en") continue;
            for (const auto& [key, value] : s.texts) {
                english_.emplace(key, value);
                keys_.push_back(key);
                patterns_.push_back(compile_pattern(key, value));
            }
        }
#ifdef _WIN32
        std::wstring exe(32768, L'\0');
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (n > 0 && n < exe.size()) {
            exe.resize(n);
            dir_ = std::filesystem::path(exe).parent_path() / L"lang";
        }
#endif
        tables_.push_back(build_table("en", nullptr));
        current_.store(tables_.back().get(), std::memory_order_release);
    }

    const Table* current() const noexcept { return current_.load(std::memory_order_acquire); }
    const std::vector<Pattern>& patterns() const noexcept { return patterns_; }
    const std::vector<std::string>& keys() const noexcept { return keys_; }

    bool select(std::string_view id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto file = read_file_source(id, true);
        if (!file && !find_builtin(id)) {
            report_broken_files(*current_.load(std::memory_order_acquire));
            return false;
        }
        tables_.push_back(build_table(id, file ? &*file : nullptr));
        current_.store(tables_.back().get(), std::memory_order_release);
        // 選択していない言語のファイルも、読み込めない物は理由を知らせる(「言語」の一覧に出ない理由が分かるように)
        for (const std::string& other : file_ids()) {
            if (other != id) (void)read_file_source(other, true);
        }
        report_broken_files(*tables_.back());
        return true;
    }

    std::vector<LanguageInfo> list() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<LanguageInfo> out;
        for (const auto& s : builtin_) out.push_back(s.info);
        std::vector<LanguageInfo> extra;
        for (const std::string& id : file_ids()) {
            const auto src = read_file_source(id, false);
            if (!src) continue;
            const auto known = std::find_if(out.begin(), out.end(), [&](const LanguageInfo& l) { return l.id == id; });
            if (known != out.end()) {
                *known = src->info;
            } else {
                extra.push_back(src->info);
            }
        }
        std::sort(extra.begin(), extra.end(), [](const LanguageInfo& a, const LanguageInfo& b) { return a.id < b.id; });
        out.insert(out.end(), extra.begin(), extra.end());
        return out;
    }

    void set_dir(const std::filesystem::path& dir) {
        std::lock_guard<std::mutex> lock(mutex_);
        dir_ = dir;
    }

    std::vector<std::wstring> take_messages() {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::exchange(messages_, {});
    }

private:
    const Source* find_builtin(std::string_view id) const noexcept {
        for (const auto& s : builtin_) {
            if (s.info.id == id) return &s;
        }
        return nullptr;
    }

    static bool is_safe_id(std::string_view id) noexcept {
        return !id.empty() && id.size() <= 32 && std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
    }

    // lang フォルダにある言語ファイルの名前(.json を除いた部分)
    std::vector<std::string> file_ids() const {
        std::vector<std::string> out;
        std::error_code ec;
        std::filesystem::directory_iterator it(dir_, ec);
        const std::filesystem::directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec || it->path().extension() != L".json") continue;
            out.push_back(utf16_to_utf8(it->path().stem().native()));
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    std::optional<Source> read_file_source(std::string_view id, bool report) {
        if (dir_.empty()) return std::nullopt;
        const auto path = dir_ / (utf8_to_utf16(id) + L".json");
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec) return std::nullopt; // ファイルが無い時は、exe の中の文を使う
        std::string error;
        if (!is_safe_id(id)) {
            error = "file name has unusable characters";
        } else if (size > MAX_FILE_BYTES) {
            error = "file is too large";
        } else {
            std::ifstream in(path, std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (in.is_open()) {
                if (auto src = parse_source(id, bytes, &error)) return src;
            } else {
                error = "cannot open the file";
            }
        }
        if (report) broken_files_.emplace_back(std::string(id), std::move(error));
        return std::nullopt;
    }

    std::unique_ptr<Table> build_table(std::string_view id, const Source* file) {
        auto table = std::make_unique<Table>();
        const Source* builtin = find_builtin(id);
        table->info = file ? file->info : (builtin ? builtin->info : LanguageInfo{});
        if (table->info.id.empty()) table->info.id = std::string(id);

        std::unordered_map<std::string_view, std::string_view> best;
        for (const auto& [key, value] : english_) best.emplace(key, value);

        std::vector<std::string> bad_marks;
        std::size_t unknown = 0;
        auto overlay = [&](const Source& src, bool from_file) {
            for (const auto& [key, value] : src.texts) {
                const auto en = english_.find(key);
                if (en == english_.end()) {
                    if (from_file) ++unknown;
                    continue;
                }
                if (!marks_ok(key, en->second, value)) {
                    if (from_file) bad_marks.push_back(key);
                    continue;
                }
                best[en->first] = value;
            }
        };
        if (builtin) overlay(*builtin, false);
        if (file) overlay(*file, true);

        table->texts.reserve(best.size());
        for (const auto& [key, value] : best) table->texts.emplace(std::string(key), utf8_to_utf16(value));

        report_broken_files(*table);
        const std::wstring file_name = utf8_to_utf16(id) + L".json";
        for (const auto& key : bad_marks) {
            add_message(*table, "log.lang_marks_differ", { { "file", file_name }, { "key", key } });
        }
        if (unknown > 0) {
            add_message(*table, "log.lang_unknown_keys", { { "file", file_name }, { "count", unknown } });
        }
        return table;
    }

    // 知らせの文も、選択した言語で書く
    void add_message(const Table& table, std::string_view key, std::initializer_list<Arg> args) {
        const auto it = table.texts.find(key);
        if (it == table.texts.end()) return;
        std::wstring message = fill(it->second, args);
        if (std::find(messages_.begin(), messages_.end(), message) == messages_.end()) messages_.push_back(std::move(message));
    }

    void report_broken_files(const Table& table) {
        for (const auto& [id, reason] : broken_files_) {
            add_message(table, find_builtin(id) ? "log.lang_file_broken" : "log.lang_file_skipped",
                        { { "file", utf8_to_utf16(id) + L".json" }, { "reason", translate_word(table, reason) } });
        }
        broken_files_.clear();
    }

public:
    static std::wstring fill(std::wstring_view tmpl, std::initializer_list<Arg> args) {
        std::wstring out;
        out.reserve(tmpl.size() + 32);
        std::size_t pos = 0;
        while (pos < tmpl.size()) {
            const std::size_t open = tmpl.find(L'{', pos);
            const std::size_t close = (open == std::wstring_view::npos) ? std::wstring_view::npos : tmpl.find(L'}', open);
            if (close == std::wstring_view::npos) break;
            out.append(tmpl.substr(pos, open - pos));
            const std::wstring_view name = tmpl.substr(open + 1, close - open - 1);
            const auto it = std::find_if(args.begin(), args.end(), [&](const Arg& a) {
                return a.name.size() == name.size() &&
                       std::equal(a.name.begin(), a.name.end(), name.begin(),
                                  [](char c, wchar_t w) { return static_cast<wchar_t>(static_cast<unsigned char>(c)) == w; });
            });
            if (it != args.end()) out.append(it->value);
            else out.append(tmpl.substr(open, close - open + 1));
            pos = close + 1;
        }
        out.append(tmpl.substr(std::min(pos, tmpl.size())));
        return out;
    }

private:
    std::mutex mutex_;
    std::vector<Source> builtin_;
    std::unordered_map<std::string, std::string> english_;
    std::vector<std::string> keys_;
    std::vector<Pattern> patterns_;
    std::filesystem::path dir_;
    std::vector<std::unique_ptr<Table>> tables_; // 使い終わった言語も残す(text() が返した文を消さないため)
    std::atomic<const Table*> current_{nullptr};
    std::vector<std::pair<std::string, std::string>> broken_files_; // 名前(.json を除く)と、読み込めない理由
    std::vector<std::wstring> messages_;
};

Store& store() {
    static Store* s = new Store(); // 終わりの処理の順番に左右されないように、消さない
    return *s;
}

std::atomic<uint32_t> g_generation{0};

const Pattern* find_whole(std::string_view group, std::string_view s, std::vector<std::string_view>& best_caps) {
    const Pattern* best = nullptr;
    for (const auto& p : store().patterns()) {
        if (std::string_view(p.key).substr(0, group.size()) != group) continue;
        if (best && p.literal_len <= best->literal_len) continue;
        std::vector<std::string_view> caps(p.names.size());
        std::size_t end = 0;
        int budget = 20000;
        if (match_piece(p, s, 0, 0, caps, end, budget) && end == s.size()) {
            best = &p;
            best_caps = std::move(caps);
        }
    }
    return best;
}

std::wstring fill_captures(const Table& table, const Pattern& p, const std::vector<std::string_view>& caps);

// 入る言葉(「読み込み」「書き込み」など)にも訳があれば、置き換える。「, 」で並んだ言葉は、1つずつ置き換える。
std::wstring translate_word(const Table& table, std::string_view word) {
    std::vector<std::string_view> inner;
    if (word.empty()) return {};
    if (const Pattern* p = find_whole("word.", word, inner)) return fill_captures(table, *p, inner);
    if (word.find(", ") == std::string_view::npos) return utf8_to_utf16(word);
    std::wstring out;
    std::size_t pos = 0;
    while (true) {
        const std::size_t comma = word.find(", ", pos);
        const std::string_view piece = word.substr(pos, comma == std::string_view::npos ? comma : comma - pos);
        const Pattern* p = piece.empty() ? nullptr : find_whole("word.", piece, inner);
        if (!p) return utf8_to_utf16(word); // 知らない言葉が混じる時は、元のまま
        if (!out.empty()) out.append(table.info.list_separator);
        out.append(fill_captures(table, *p, inner));
        if (comma == std::string_view::npos) return out;
        pos = comma + 2;
    }
}

std::wstring fill_captures(const Table& table, const Pattern& p, const std::vector<std::string_view>& caps) {
    const auto it = table.texts.find(p.key);
    std::wstring_view tmpl = (it != table.texts.end()) ? std::wstring_view(it->second) : std::wstring_view{};
    std::wstring out;
    std::size_t pos = 0;
    while (pos < tmpl.size()) {
        const std::size_t open = tmpl.find(L'{', pos);
        const std::size_t close = (open == std::wstring_view::npos) ? std::wstring_view::npos : tmpl.find(L'}', open);
        if (close == std::wstring_view::npos) break;
        out.append(tmpl.substr(pos, open - pos));
        const std::string name = utf16_to_utf8(std::wstring(tmpl.substr(open + 1, close - open - 1)));
        const auto n = std::find(p.names.begin(), p.names.end(), name);
        if (n != p.names.end()) {
            out.append(translate_word(table, caps[static_cast<std::size_t>(n - p.names.begin())]));
        }
        pos = close + 1;
    }
    out.append(tmpl.substr(std::min(pos, tmpl.size())));
    return out;
}

// 当てはまった型と、印に入った言葉
struct Match {
    const Pattern* pattern{nullptr};
    std::vector<std::string_view> caps;
    std::size_t end{0};
};

// 頭から順に、固定の部分が一番長い型を当てはめる。残りに当てはまる型が無い時は、次に長い型で試し直す。
bool split_sentences(std::string_view group, std::string_view s, std::vector<Match>& chosen, int& tries) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    if (s.empty()) return !chosen.empty();
    if (--tries < 0) return false;
    std::vector<Match> found;
    for (const auto& p : store().patterns()) {
        if (std::string_view(p.key).substr(0, group.size()) != group) continue;
        Match m{ &p, std::vector<std::string_view>(p.names.size()), 0 };
        int budget = 20000;
        if (match_piece(p, s, 0, 0, m.caps, m.end, budget) && m.end > 0) found.push_back(std::move(m));
    }
    std::stable_sort(found.begin(), found.end(), [](const Match& a, const Match& b) {
        return a.pattern->literal_len > b.pattern->literal_len;
    });
    for (auto& m : found) {
        const std::size_t end = m.end;
        chosen.push_back(std::move(m));
        if (split_sentences(group, s.substr(end), chosen, tries)) return true;
        chosen.pop_back();
    }
    return false;
}

bool translate_generated(std::string_view group, std::string_view english, std::wstring* out) {
    std::vector<Match> chosen;
    int tries = 500;
    if (!split_sentences(group, english, chosen, tries)) return false;
    if (out) {
        const Table& table = *store().current();
        for (std::size_t i = 0; i < chosen.size(); ++i) {
            if (i > 0) out->append(table.info.sentence_separator);
            out->append(fill_captures(table, *chosen[i].pattern, chosen[i].caps));
        }
    }
    return true;
}

} // namespace

Arg::Arg(std::string_view n, std::string_view utf8) : name(n), value(utf8_to_utf16(utf8)) {}
Arg::Arg(std::string_view n, double v, int decimals) : name(n), value(number(v, decimals)) {}

std::wstring number(double value, int decimals) {
    if (!std::isfinite(value)) return L"-";
    char buf[512]{};
    const int n = std::snprintf(buf, sizeof(buf), "%.*f", std::clamp(decimals, 0, 9), value);
    if (n <= 0 || n >= static_cast<int>(sizeof(buf))) return L"-";
    return std::wstring(buf, buf + n);
}

const wchar_t* text(std::string_view key) noexcept {
    try {
        const Table* t = store().current();
        const auto it = t->texts.find(key);
        return it != t->texts.end() ? it->second.c_str() : L"[?]";
    } catch (...) {
        return L"";
    }
}

std::wstring format(std::string_view key, std::initializer_list<Arg> args) {
    return Store::fill(text(key), args);
}

std::wstring generated(std::string_view group, std::string_view english_utf8) {
    std::wstring out;
    if (!english_utf8.empty() && translate_generated(group, english_utf8, &out)) return out;
    return utf8_to_utf16(english_utf8);
}

bool generated_matches(std::string_view group, std::string_view english_utf8) {
    return translate_generated(group, english_utf8, nullptr);
}

std::vector<LanguageInfo> available_languages() { return store().list(); }

const LanguageInfo& current_language() noexcept { return store().current()->info; }

bool set_language(std::string_view id) {
    if (!store().select(id)) return false;
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

uint32_t generation() noexcept { return g_generation.load(std::memory_order_acquire); }

std::vector<std::wstring> take_messages() { return store().take_messages(); }

void set_language_directory(const std::filesystem::path& dir) { store().set_dir(dir); }

std::vector<std::string> all_keys() { return store().keys(); }

} // namespace stuttometer::i18n
