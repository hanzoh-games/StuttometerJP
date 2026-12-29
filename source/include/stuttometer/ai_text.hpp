#pragma once

// AI に渡す文(「AI 用にコピー」)を作る。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 1回の記録を、記録中のメモリか、保存したファイルから集めて、
// プロンプト・記録の概要・カクつきなどの一覧・PC とゲームの設定の情報を、1つの文にする。
// ユーザー名とファイルの場所は入れない。

#include "stuttometer/correlator.hpp"
#include "stuttometer/network_event.hpp"
#include "stuttometer/session_benchmark.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stuttometer {

// 一覧の1行にする物
struct AiRecord {
    enum class Kind : uint8_t { Stutter, UnevenFrames, Audio, Network };
    struct Cause {
        std::string hypothesis;
        double confidence{0.0};
        std::string part;    // 関係するアプリやドライバー(記録しているゲームの時は空)
        double part_ms{0.0}; // それにかかった時間(停止時間とほとんど同じ時は 0)
    };

    Kind kind{Kind::Stutter};
    std::string time_utc;
    std::string process;
    uint32_t target_pid{0};
    double ms{0.0};       // 停止時間。不規則なフレーム間隔では続いた時間、通信では長かった方の時間
    uint32_t glitches{0}; // 音切れの回数
    std::vector<Cause> causes;
    EventContextClass scene{EventContextClass::UNCLASSIFIED};
    std::optional<NetworkEvent> network;
};

// 1回の記録
struct AiRecording {
    std::string started_utc;                 // 記録を始めた時刻(分からない時は空)
    std::vector<AiRecord> records;           // 起きた順
    std::optional<BenchmarkSummary> summary; // 記録を停止した時のまとめ(記録中は空)
    bool summary_was_saved{true};            // false = まとめが保存されていないので、1件ずつの記録から作り直した
    uint32_t deleted_records{0};             // 保存する件数の上限を超えたので、既に削除されている件数

    // 「記録の概要」で数えない物(小さなカクつき・除外したシーン切り替え)は入れない
    void add(const DiagnosticReport& report);
};

// アプリを起動した後の、一番新しい1回の記録。記録するスレッドと、画面のスレッドの両方から使う
class LatestRecording {
public:
    void start();                                                          // 記録を開始した時。前の記録は忘れる
    void add(const DiagnosticReport& report, SessionBenchmark* benchmark); // benchmark に数えるのと同時に足す(件数が食い違わないように)
    void stop(const BenchmarkSummary& summary);                            // この後に「記録の概要」でリセットしても、数は残る
    void forget();                                                         // 「消去」を押した時
    // まだ無い時は空。記録中は、benchmark の今のまとめを入れる
    [[nodiscard]] std::optional<AiRecording> get(const SessionBenchmark* benchmark) const;

private:
    mutable std::mutex mutex_;
    std::optional<AiRecording> recording_;
};

// 保存したファイルの中身から、AI に渡す文に使う物だけを読み戻す
[[nodiscard]] DiagnosticReport report_from_json(const nlohmann::json& json);
[[nodiscard]] BenchmarkSummary summary_from_json(const nlohmann::json& json);

// dir に保存してある、一番新しい1回分の記録を読む
struct AiReadResult {
    enum class Status : uint8_t { Ok, NoFile, CannotRead };
    Status status{Status::NoFile};
    AiRecording recording;
    std::filesystem::path file; // 読んだファイル(いくつかある時は、最初の物)
};
[[nodiscard]] AiReadResult read_latest_recording(const std::filesystem::path& dir);

// ChatGPT は、1万文字を超える文を貼り付けると、ファイルの添付に変える。その手前で収める
inline constexpr std::size_t AI_TEXT_MAX_CHARS = 9'500;

// 貼り付けた時の文字数(改行は、2文字と数えられる事がある)
[[nodiscard]] std::size_t pasted_length(std::wstring_view text) noexcept;

// 選択中の言語の文にする。pc_info は、PC とゲームの設定の情報の文(保存に同意していない時は空)。
// カクつき・音切れ・通信の遅延が1件も無い時は、空の文を返す。
[[nodiscard]] std::wstring make_ai_text(const AiRecording& recording, std::wstring_view pc_info, std::size_t max_chars = AI_TEXT_MAX_CHARS);

} // namespace stuttometer
