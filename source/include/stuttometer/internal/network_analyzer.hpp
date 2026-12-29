#pragma once

// ゲームの接続から読んだ値の並びから、通信の遅延と中断を見つける。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// Windows の命令は使わない(作り物の値で確かめられるように)。時刻は、どこかを 0 にしたミリ秒。

#include "stuttometer/network_event.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

namespace stuttometer {

// 1ミリ秒ごとに数えて、真ん中の値を出す
class ResponseHistogram {
public:
    void add(double ms) noexcept;
    [[nodiscard]] uint64_t count() const noexcept { return count_; }
    [[nodiscard]] double median() const noexcept;
    void clear() noexcept;

private:
    std::array<uint32_t, 1001> bins_{};
    uint64_t count_{0};
};

class NetworkAnalyzer {
public:
    // 1つの接続から、1回に読んだ値。読めなかった物は空
    struct Reading {
        struct Data {
            uint32_t first_unanswered{0}; // まだ返事が無い、一番古いデータの番号
            uint32_t next{0};             // 次に送るデータの番号
            uint32_t received{0};         // 次に受け取るはずのデータの番号
            uint64_t bytes_out{0};
            uint64_t bytes_in{0};
        };
        struct Path {
            uint32_t resent_packets{0};
            uint32_t timeouts{0};
            uint32_t samples{0};       // Windows が往復の時間を測った回数
            uint32_t last_rtt_ms{0};
            uint32_t smoothed_rtt_ms{0};
        };
        std::optional<Data> data;
        std::optional<Path> path;
        std::optional<uint32_t> waiting_bytes; // 途中が欠けているので、ゲームに渡せないデータの量
    };

    struct Found {
        double start_ms{0.0};
        NetworkEvent event;
    };

    struct Period {
        double start_ms{0.0};
        double usual_ms{0.0};
        double max_ms{0.0};
        std::optional<double> stopped_max_ms;
        uint64_t resent_packets{0};
    };

    explicit NetworkAnalyzer(double threshold_ms) noexcept : threshold_ms_(threshold_ms) {}

    // ゲームの画面が手前にあるか。手前に無い間は、件数にも値にも入れない
    void set_counting(bool counting) noexcept { counting_ = counting; }

    void read(uint32_t connection, double now_ms, const Reading& reading);
    // 接続が切れた。ゲームがふつうに閉じた時は、遅れていないので、記録にならない
    void closed(uint32_t connection, double now_ms);
    // 家のルーターに送った信号の結果(応答が無かった時は空)
    void router_reply(double sent_ms, std::optional<double> response_ms);
    // 時間がたったら決まる物を決める。定期的に呼ぶ
    void tick(double now_ms);
    // 残りを全部決める(記録を止める時・ゲームが終わった時)。接続は全部忘れる
    void finish(double now_ms);

    [[nodiscard]] std::vector<Found> take_found();

    // 測る対象の接続か(送信と受信の両方が続いている物)
    [[nodiscard]] bool is_target(uint32_t connection) const;
    [[nodiscard]] bool has_target() const;
    // 返事が遅れているか、遅れそうな接続がある
    [[nodiscard]] bool watch_closely() const;

    // 集計(件数は入れない。状態と、どう測ったかも入れない)
    void clear_totals(double now_ms);
    [[nodiscard]] NetworkSummary totals() const;
    [[nodiscard]] std::vector<Period> periods() const;

private:
    struct Mark {
        uint32_t end{0};
        double sent_ms{0.0};
    };
    struct Resend {
        double ms{0.0};
        uint32_t packets{0};
        uint32_t timeouts{0};
    };
    struct Point {
        double ms{0.0};
        double response_ms{0.0};
    };
    struct Episode {
        bool active{false};
        bool counted{false}; // ゲームの画面が手前にある間に、遅れた
        double start_ms{0.0};
        double end_ms{0.0};
        double response_ms{0.0}; // 返事が来るまでの時間の、一番長い物(遅れていない時は 0)
        double stopped_ms{0.0};  // データの受信が停止した時間の、一番長い物(停止していない時は 0)
        double usual_ms{0.0};
        bool lost{false};
    };
    struct Connection {
        bool started{false};
        double last_read_ms{0.0};
        Reading last;
        std::optional<uint32_t> next; // 送ったデータの、一番先の番号(送り直しで戻っても、戻さない)
        bool numbers_move{false};     // 送った番号を読めている
        std::deque<Mark> marks;   // 返事を待っているデータ
        std::optional<double> unanswered_ms; // 返事が遅れたまま、まだ来ていない時の、待っている時間
        std::optional<double> gap_start_ms;
        // 送信と受信があった秒(下の桁が今の秒)
        int64_t second{0};
        uint32_t busy_seconds{0};
        bool sent{false};
        bool received{false};
        bool target{false};
        std::deque<double> waits;    // 最近の、返事が来るまでの時間
        std::deque<double> smoothed; // 同じ時の、Windows が測った往復の時間
        double usual_ms{0.0};        // 表示する「普段の時間」
        double usual_limit_ms{0.0};  // 遅れたかを決める時の「普段の時間」
        std::deque<Point> points;
        std::deque<Resend> resends;
        Episode episode;
        bool late{false};
        bool almost_late{false};
        bool muted{false}; // 長く続いているので、1件を記録し終えた
    };
    struct Waiting {
        double start_ms{0.0};
        double end_ms{0.0};
        double ready_ms{0.0};
        NetworkEvent event;
    };
    struct RouterReply {
        double sent_ms{0.0};
        std::optional<double> response_ms;
    };

    void restart(Connection& c, double now_ms, const Reading& reading);
    void count_second(Connection& c, double now_ms);
    void add_wait(Connection& c, double at_ms, double wait_ms, const Reading& reading);
    void note_late(Connection& c, double start_ms, double end_ms, double wait_ms, bool missing);
    void note_stopped(const Connection& c, double stopped_ms);
    void finish_episode(Connection& c, double now_ms);
    void judge_place(Waiting& waiting) const;
    void settle(double now_ms, bool everything);
    void start_period(double now_ms);

    double threshold_ms_;
    bool counting_{true};
    std::map<uint32_t, Connection> connections_;
    std::vector<Waiting> waiting_;
    std::vector<Found> found_;
    std::deque<RouterReply> router_;

    // 集計
    ResponseHistogram all_;
    double max_ms_{0.0};
    std::optional<double> stopped_max_ms_;
    uint64_t resent_{0};
    ResponseHistogram router_all_;
    double router_max_ms_{0.0};
    uint64_t router_no_replies_{0};
    double totals_start_ms_{0.0};
    std::vector<Period> done_periods_;
    ResponseHistogram period_all_;
    Period period_;
};

} // namespace stuttometer
