#pragma once

// ゲームとサーバーの間の通信の遅れを、記録している間ずっと測る。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// - 遅れは、Windows が接続ごとに数えている値(TCP の拡張統計)を読んで調べる。通信の中身は読まない。
//   値を数えるように頼むには、管理者の許可が要る。
// - 家の中か外かは、家のルーターに、応答を調べる小さな信号(ICMP)を送って調べる。
//   ルーターより先(インターネット)には届かない形で送る。

#include "stuttometer/internal/network_analyzer.hpp"

#include <array>
#include <compare>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace stuttometer {

struct TcpConnection {
    bool v6{false};
    std::array<uint8_t, 16> local_address{}; // IPv4 は初めの4つ。並びは、Windows から受け取ったまま
    std::array<uint8_t, 16> remote_address{};
    uint32_t local_scope{0};
    uint32_t remote_scope{0};
    uint32_t local_port{0};
    uint32_t remote_port{0};
    auto operator<=>(const TcpConnection&) const = default;
};

// 値を読む所。検査の時は、作り物に差し替える
class NetworkSource {
public:
    struct Enabled {
        bool data{false};
        bool path{false};
        bool received{false};
        uint32_t error{0}; // できなかった時の、Windows の番号
        [[nodiscard]] bool any() const noexcept { return data || path; }
    };

    virtual ~NetworkSource() = default;
    // つながっている接続(この PC の中だけの物は除く)
    [[nodiscard]] virtual std::vector<TcpConnection> connections(uint32_t pid) = 0;
    // 値を数えるように頼む
    [[nodiscard]] virtual Enabled enable(const TcpConnection& connection) = 0;
    // 今の値を読む。everything が偽の時は、送った番号と受け取った番号だけ。戻り値は Windows の番号(0 = 読めた)
    [[nodiscard]] virtual uint32_t read(const TcpConnection& connection, const Enabled& enabled, bool everything,
                                        NetworkAnalyzer::Reading& out) = 0;
    // 接続が通る、家のルーターのアドレス(分からない時は 0)
    [[nodiscard]] virtual uint32_t router_for(const TcpConnection& connection) = 0;
    // ルーターに信号を送り、応答までのミリ秒を返す(応答が無い時は空)
    [[nodiscard]] virtual std::optional<double> ask_router(uint32_t router) = 0;
};

[[nodiscard]] std::unique_ptr<NetworkSource> make_windows_network_source();

class NetworkMonitor {
public:
    struct Event {
        uint32_t target_pid{0};
        uint64_t start_qpc{0};
        std::string start_utc;
        NetworkEvent event;
    };

    explicit NetworkMonitor(double threshold_ms, std::unique_ptr<NetworkSource> source = make_windows_network_source());
    ~NetworkMonitor();
    NetworkMonitor(const NetworkMonitor&) = delete;
    NetworkMonitor& operator=(const NetworkMonitor&) = delete;

    // 測るゲーム(まだ見つからない時・終わった時は 0)
    void set_target(uint32_t pid);
    // ゲームの画面が手前にあるか。手前に無い間の遅れは、記録しない(カクつきと同じ)
    void set_counting(bool counting);
    // 見つかった遅延・中断を取り出す
    [[nodiscard]] std::vector<Event> take_events();
    // 集計(記録した件数は入れない)
    [[nodiscard]] NetworkSummary summary() const;
    void clear_totals();
    // 止める。途中の1件があれば、決めてから止める(take_events で取り出せる)
    void stop();

private:
    struct Open {
        uint32_t id{0};
        TcpConnection connection;
        NetworkSource::Enabled enabled;
    };

    void read_loop();
    void ask_loop();
    void refresh_connections(std::vector<Open>& open, uint32_t pid);
    void find_router(const std::vector<Open>& open);
    void tell_status(uint32_t pid);
    void collect_found(uint32_t pid);
    [[nodiscard]] double now_ms() const;

    const std::unique_ptr<NetworkSource> source_;
    const uint64_t qpc_frequency_;
    const uint64_t qpc_start_;

    mutable std::mutex mutex_; // ここから下を守る
    std::condition_variable changed_;
    NetworkAnalyzer analyzer_;
    std::vector<Event> events_;
    bool stopping_{false};
    uint32_t target_{0};
    double target_since_ms_{0.0};
    uint32_t next_id_{1};
    uint32_t router_{0};
    double router_checked_ms_{-1.0e9};
    bool had_target_{false};
    bool told_{false}; // 測れたか・測れないかを、もう知らせた
    NetworkSummary checks_; // どう測ったか(件数と値は入れない)

    std::thread reader_;
    std::thread asker_;
};

} // namespace stuttometer
