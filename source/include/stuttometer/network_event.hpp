#pragma once

// 通信の遅延と中断の、記録の形。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// サーバーのアドレスと番号は、ここにも、保存するファイルにも入れない。

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stuttometer {

// 遅延が起きた場所。家の中 = PC とルーターの間、家の外 = ルーターより先
enum class NetworkPlace : uint8_t { Unknown, InsideHome, OutsideHome };

[[nodiscard]] constexpr std::string_view network_place_to_string(NetworkPlace place) noexcept {
    switch (place) {
        case NetworkPlace::InsideHome:  return "inside_home";
        case NetworkPlace::OutsideHome: return "outside_home";
        case NetworkPlace::Unknown:     break;
    }
    return "unknown";
}

// 通信の遅延・中断の1件
struct NetworkEvent {
    struct Response {
        double offset_ms{0.0};   // 遅延が始まった時からの時間(始まる前は負)
        double response_ms{0.0}; // 返事が来るまでの時間
    };

    bool interruption{false};          // 1秒以上止まったか、遅れたまま接続が切れた
    double response_ms{0.0};           // 返事が来るまでの時間(一番長い物)。返事が遅れていない時は 0
    double stopped_ms{0.0};            // 受け取るデータの途中が欠けて、続きをゲームに渡せなかった時間(一番長い物)。遅延になる長さの欠けが無い時は 0
    double usual_ms{0.0};              // 普段の、返事が来るまでの時間
    double threshold_ms{0.0};          // 普段より何ミリ秒以上遅い時に記録するか(設定の値)
    double lasted_ms{0.0};             // 遅れ始めてから、元に戻るまで
    uint32_t resent_packets{0};
    uint32_t resend_timeouts{0};
    bool connection_lost{false};
    NetworkPlace place{NetworkPlace::Unknown};
    std::optional<double> router_ms;       // 遅延の間の、家のルーターの応答(一番遅い物。応答が無かった時は空)
    std::optional<double> router_usual_ms; // 家のルーターの、普段の応答(調べられない時は空)
    std::vector<Response> responses;       // 始まる少し前から、終わった後まで

    [[nodiscard]] bool late_reply() const noexcept { return response_ms > 0.0; }
    [[nodiscard]] bool missing_received_data() const noexcept { return stopped_ms > 0.0; }
    // 両方が起きた時は、長かった方の名前と時間を表示する
    [[nodiscard]] bool mainly_stopped() const noexcept { return stopped_ms > response_ms; }
    [[nodiscard]] double longest_ms() const noexcept { return std::max(response_ms, stopped_ms); }
};

// 1回の記録の全体
enum class NetworkStatus : uint8_t {
    Off,          // 設定で、通信の遅延を検出しない事にしている
    AllApps,      // 対象が「すべてのアプリ」
    GameNotFound, // 対象のゲームが、まだ見つからない
    NoConnection, // 測れる接続が無い(オフラインのゲームや、別の方式で通信するゲーム)
    Failed,       // Windows の機能が使えなかった
    Measured
};

[[nodiscard]] constexpr std::string_view network_status_to_string(NetworkStatus status) noexcept {
    switch (status) {
        case NetworkStatus::Off:          return "turned_off_in_settings";
        case NetworkStatus::AllApps:      return "no_target_game_selected";
        case NetworkStatus::GameNotFound: return "game_not_found";
        case NetworkStatus::NoConnection: return "no_measurable_connection";
        case NetworkStatus::Failed:       return "windows_function_failed";
        case NetworkStatus::Measured:     break;
    }
    return "measured";
}

struct NetworkSummary {
    struct Period {
        std::string time_utc; // 始まりの時刻
        double usual_ms{0.0};
        double max_ms{0.0};
        std::optional<double> stopped_max_ms;
        uint64_t resent_packets{0};
    };

    NetworkStatus status{NetworkStatus::Off};

    // 測った値(ゲームの画面が手前にある間)
    double usual_ms{0.0};
    double max_ms{0.0};                   // 返事が来るまでの時間の、一番長い物
    std::optional<double> stopped_max_ms; // データの受信が停止した時間の、一番長い物(停止しなかった時は 0。調べられない時は空)
    uint64_t responses{0};
    uint64_t resent_packets{0};
    double threshold_ms{0.0};
    std::vector<Period> periods; // 5分ごと
    std::optional<double> router_usual_ms;
    std::optional<double> router_max_ms;
    uint64_t router_replies{0};
    uint64_t router_no_replies{0};

    // 記録した件数
    uint64_t delays{0};
    uint64_t interruptions{0};
    uint64_t inside_home{0};
    uint64_t outside_home{0};
    uint64_t place_unknown{0};

    // どう測ったか(測れない時に、原因を調べるための値)
    uint32_t connections_found{0};
    uint32_t connections_measured{0};
    uint64_t reads{0};
    uint64_t late_reads{0};        // 読む間隔が、予定より長くあいた回数
    bool by_round_trip_samples{false}; // 送った番号を読めないので、Windows が測った往復の時間を使った
    uint32_t enable_error{0};      // Windows の機能を有効にできなかった時の番号
    uint32_t read_error{0};

    [[nodiscard]] uint64_t recorded() const noexcept { return delays + interruptions; }
    // 一覧に並ぶ記録の中の、一番長い時間と同じ数え方
    [[nodiscard]] double longest_ms() const noexcept { return std::max(max_ms, stopped_max_ms.value_or(0.0)); }
};

} // namespace stuttometer
