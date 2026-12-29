// ゲームの接続から読んだ値の並びから、通信の遅延と中断を見つける。説明は network_analyzer.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/internal/network_analyzer.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace stuttometer {

namespace {

constexpr double LONGEST_INTERVAL_MS = 20.0;    // 読む間隔が、これより長くあいた時は、PC の側の遅れとみなす
constexpr double RESTART_AFTER_MS = 2000.0;     // スリープなどで、これより長くあいた時は、やり直す
constexpr int    WATCHED_SECONDS = 10;          // 直前の10秒のうち
constexpr int    BUSY_SECONDS = 5;              // 5秒以上、送信と受信の両方があれば、測る対象にする
constexpr size_t MIN_WAITS = 10;                // 普段の時間が決まる数
constexpr size_t MAX_WAITS = 240;
constexpr double JOIN_WITHIN_MS = 1000.0;       // この間に続けて起きた物は、1件にまとめる
constexpr double LONGEST_EPISODE_MS = 60000.0;
constexpr double INTERRUPTION_MS = 1000.0;      // これより長く止まった時は、中断とみなす
constexpr double ROUTER_WAIT_MS = 600.0;        // 送った信号の結果が出るまで待つ時間(信号の時間切れは 500)
constexpr double SMOOTHED_MARGIN_MS = 50.0;     // Windows が測った往復の時間を、信じる範囲
constexpr double POINTS_BEFORE_MS = 5000.0;     // グラフに入れる、始まる前の時間
constexpr double KEEP_POINTS_MS = 70000.0;
constexpr size_t MAX_RESPONSES = 200;
constexpr size_t MIN_ROUTER_REPLIES = 5;
constexpr size_t RECENT_ROUTER_REPLIES = 60;
constexpr double KEEP_ROUTER_MS = 130000.0;
constexpr double SLOW_ROUTER_MS = 50.0;
constexpr double PERIOD_MS = 300000.0;          // 5分
constexpr size_t MAX_PERIODS = 600;
constexpr uint32_t MOST_UNANSWERED_BYTES = 64u * 1024u * 1024u;

// 番号は 32ビットで一周するので、差で比べる
[[nodiscard]] bool newer(uint32_t a, uint32_t b) noexcept { return static_cast<int32_t>(a - b) > 0; }

[[nodiscard]] double median_of(std::vector<double> values) {
    if (values.empty()) return 0.0;
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}

[[nodiscard]] double median_of(const std::deque<double>& values) {
    return median_of(std::vector<double>(values.begin(), values.end()));
}

} // namespace

void ResponseHistogram::add(double ms) noexcept {
    const double rounded = std::clamp(std::round(ms), 0.0, static_cast<double>(bins_.size() - 1));
    ++bins_[static_cast<size_t>(rounded)];
    ++count_;
}

double ResponseHistogram::median() const noexcept {
    uint64_t seen = 0;
    for (size_t i = 0; i < bins_.size(); ++i) {
        seen += bins_[i];
        if (seen * 2 > count_) return static_cast<double>(i);
    }
    return 0.0;
}

void ResponseHistogram::clear() noexcept {
    bins_.fill(0);
    count_ = 0;
}

void NetworkAnalyzer::restart(Connection& c, double now_ms, const Reading& reading) {
    c = Connection{};
    c.started = true;
    c.last_read_ms = now_ms;
    c.last = reading;
    c.second = static_cast<int64_t>(std::floor(now_ms / 1000.0));
}

void NetworkAnalyzer::count_second(Connection& c, double now_ms) {
    const int64_t second = static_cast<int64_t>(std::floor(now_ms / 1000.0));
    if (second != c.second) {
        const int64_t passed = second - c.second;
        c.busy_seconds = (passed > 0 && passed < 32) ? (c.busy_seconds << passed) : 0;
        c.second = second;
        c.sent = false;
        c.received = false;
        constexpr uint32_t finished = ((1u << WATCHED_SECONDS) - 1u) << 1; // 今の秒は、まだ途中なので数えない
        if (std::popcount(c.busy_seconds & finished) >= BUSY_SECONDS) c.target = true;
    }
}

void NetworkAnalyzer::add_wait(Connection& c, double at_ms, double wait_ms, const Reading& reading) {
    c.waits.push_back(wait_ms);
    if (c.waits.size() > MAX_WAITS) c.waits.pop_front();
    if (reading.path && reading.path->smoothed_rtt_ms > 0) {
        c.smoothed.push_back(reading.path->smoothed_rtt_ms);
        if (c.smoothed.size() > MAX_WAITS) c.smoothed.pop_front();
    }
    const double measured = median_of(c.waits);
    const double smoothed = median_of(c.smoothed);
    const auto believable = [measured](double ms) { return ms > 0.0 && ms <= measured + SMOOTHED_MARGIN_MS; };
    c.usual_ms = believable(smoothed) ? smoothed : measured;
    c.usual_limit_ms = std::max(measured, c.usual_ms);

    c.points.push_back({ at_ms, wait_ms });
    while (!c.points.empty() && at_ms - c.points.front().ms > KEEP_POINTS_MS) c.points.pop_front();

    if (c.target && counting_) {
        const double now_usual = reading.path ? static_cast<double>(reading.path->smoothed_rtt_ms) : 0.0;
        const double usual = believable(now_usual) ? now_usual : wait_ms;
        all_.add(usual);
        period_all_.add(usual);
        max_ms_ = std::max(max_ms_, wait_ms);
        period_.max_ms = std::max(period_.max_ms, wait_ms);
    }
}

void NetworkAnalyzer::note_late(Connection& c, double start_ms, double end_ms, double wait_ms, bool missing) {
    if (c.muted) return;
    Episode& e = c.episode;
    if (!e.active) {
        e = Episode{};
        e.active = true;
        e.start_ms = start_ms;
        e.usual_ms = c.usual_ms;
    }
    e.counted = e.counted || counting_;
    e.start_ms = std::min(e.start_ms, start_ms);
    e.end_ms = std::max(e.end_ms, end_ms);
    double& longest = missing ? e.stopped_ms : e.response_ms;
    longest = std::max(longest, wait_ms);
}

// 集計。データの受信が停止した時間は、短い物も含めて数える(0 = 調べていて、停止していない)
void NetworkAnalyzer::note_stopped(const Connection& c, double stopped_ms) {
    if (!c.target || !counting_) return;
    stopped_max_ms_ = std::max(stopped_max_ms_.value_or(0.0), stopped_ms);
    period_.stopped_max_ms = std::max(period_.stopped_max_ms.value_or(0.0), stopped_ms);
}

void NetworkAnalyzer::read(uint32_t connection, double now_ms, const Reading& reading) {
    start_period(now_ms);
    Connection& c = connections_[connection];
    if (!c.started || now_ms - c.last_read_ms >= RESTART_AFTER_MS) {
        restart(c, now_ms, reading);
        return;
    }
    // 読むのが遅れた分(PC の動作が止まった時など)を、通信の遅れに数えないように、間隔を短く見る
    const double passed = now_ms - c.last_read_ms;
    const double interval = std::min(passed, LONGEST_INTERVAL_MS);
    const double moment = c.last_read_ms + interval / 2.0; // 前に読んだ後に起きた事の時刻
    const double as_of = c.last_read_ms + interval;
    const double sent_at = passed <= LONGEST_INTERVAL_MS ? moment : now_ms - LONGEST_INTERVAL_MS / 2.0;
    c.last_read_ms = now_ms;
    count_second(c, now_ms);

    std::optional<double> wait; // 今回分かった、返事が来るまでの時間(一番長い物)
    bool received = false;
    bool advanced = false; // 続きのデータを、ゲームに渡せた
    if (reading.data && c.last.data) {
        const Reading::Data& d = *reading.data;
        const Reading::Data& before = *c.last.data;
        if (d.next - d.first_unanswered <= MOST_UNANSWERED_BYTES) { // おかしい値の時は使わない
            if (!c.next) c.next = before.next;
            if (newer(d.next, *c.next)) {
                c.next = d.next;
                c.marks.push_back({ d.next, sent_at });
                c.numbers_move = true;
                c.sent = true;
            }
            while (!c.marks.empty() && !newer(c.marks.front().end, d.first_unanswered)) {
                if (!wait) wait = std::max(0.0, moment - c.marks.front().sent_ms);
                c.marks.pop_front();
            }
        }
        if (d.bytes_out > before.bytes_out) c.sent = true;
        advanced = d.received != before.received;
        received = advanced || d.bytes_in > before.bytes_in;
    }
    if (reading.path && c.last.path) {
        const Reading::Path& p = *reading.path;
        const Reading::Path& before = *c.last.path;
        if (p.samples != before.samples && !c.numbers_move) {
            wait = static_cast<double>(p.last_rtt_ms);
            c.sent = true;
            received = received || !reading.data;
        }
        const uint32_t packets = newer(p.resent_packets, before.resent_packets) ? p.resent_packets - before.resent_packets : 0;
        const uint32_t timeouts = newer(p.timeouts, before.timeouts) ? p.timeouts - before.timeouts : 0;
        if (packets > 0 || timeouts > 0) {
            c.resends.push_back({ moment, packets, timeouts });
            if (c.target && counting_) {
                resent_ += packets;
                period_.resent_packets += packets;
            }
        }
        while (!c.resends.empty() && now_ms - c.resends.front().ms > KEEP_POINTS_MS) c.resends.pop_front();
    }
    if (received) c.received = true;
    if (c.sent && c.received) c.busy_seconds |= 1u;

    // 遅れているか
    const bool judged = c.target && c.waits.size() >= MIN_WAITS;
    const double limit = c.usual_limit_ms + threshold_ms_;
    const double soon = c.usual_limit_ms + threshold_ms_ / 2.0;
    bool late = false;
    bool almost = false;
    const auto check = [&](double start_ms, double end_ms, bool missing, bool ended) {
        if (!judged) return;
        const double waited = end_ms - start_ms;
        if (waited >= limit) {
            note_late(c, start_ms, end_ms, waited, missing);
            if (!ended) late = true;
        } else if (!ended && waited >= soon) {
            almost = true;
        }
    };
    if (wait) check(moment - *wait, moment, false, true);
    c.unanswered_ms.reset();
    if (!c.marks.empty()) {
        check(c.marks.front().sent_ms, as_of, false, false);
        if (late) c.unanswered_ms = as_of - c.marks.front().sent_ms;
    }

    const bool waiting_for_missing = reading.waiting_bytes.value_or(0) > 0;
    if (reading.waiting_bytes) note_stopped(c, 0.0);
    if (c.gap_start_ms && (advanced || !waiting_for_missing)) {
        check(*c.gap_start_ms, moment, true, true);
        note_stopped(c, moment - *c.gap_start_ms);
        c.gap_start_ms.reset();
    }
    if (waiting_for_missing) {
        if (!c.gap_start_ms) c.gap_start_ms = moment;
        check(*c.gap_start_ms, as_of, true, false);
        note_stopped(c, as_of - *c.gap_start_ms);
    }
    c.late = late;
    c.almost_late = almost || late;
    if (!late) c.muted = false;

    if (wait) add_wait(c, moment, *wait, reading);

    // 前に読んだ値。読めなかった物は、前のまま残す
    if (reading.data) c.last.data = reading.data;
    if (reading.path) c.last.path = reading.path;
    c.last.waiting_bytes = reading.waiting_bytes;
}

void NetworkAnalyzer::finish_episode(Connection& c, double now_ms) {
    const Episode e = c.episode;
    c.episode = Episode{};
    if (!e.active || !e.counted) return;

    Waiting w;
    w.start_ms = e.start_ms;
    w.end_ms = e.end_ms;
    w.ready_ms = std::max(now_ms, e.end_ms + ROUTER_WAIT_MS);
    NetworkEvent& event = w.event;
    event.response_ms = e.response_ms;
    event.stopped_ms = e.stopped_ms;
    event.usual_ms = e.usual_ms;
    event.threshold_ms = threshold_ms_;
    event.lasted_ms = e.end_ms - e.start_ms;
    event.connection_lost = e.lost;
    event.interruption = e.lost || event.longest_ms() >= INTERRUPTION_MS;
    for (const Resend& r : c.resends) {
        if (r.ms < e.start_ms || r.ms > e.end_ms + LONGEST_INTERVAL_MS) continue;
        event.resent_packets += r.packets;
        event.resend_timeouts += r.timeouts;
    }
    // 点が多い時は、同じ数ずつまとめて、一番長い物を残す
    std::vector<NetworkEvent::Response> all;
    for (const Point& p : c.points) {
        if (p.ms >= e.start_ms - POINTS_BEFORE_MS) all.push_back({ p.ms - e.start_ms, p.response_ms });
    }
    if (e.lost && c.unanswered_ms) all.push_back({ e.end_ms - e.start_ms, *c.unanswered_ms }); // 返事が来なかったので、点が無い
    const size_t step = all.size() / MAX_RESPONSES + 1;
    for (size_t i = 0; i < all.size(); i += step) {
        const auto last = all.begin() + static_cast<std::ptrdiff_t>(std::min(i + step, all.size()));
        event.responses.push_back(*std::max_element(all.begin() + static_cast<std::ptrdiff_t>(i), last,
            [](const auto& a, const auto& b) { return a.response_ms < b.response_ms; }));
    }
    max_ms_ = std::max(max_ms_, e.response_ms);
    period_.max_ms = std::max(period_.max_ms, e.response_ms);
    waiting_.push_back(std::move(w));
}

void NetworkAnalyzer::closed(uint32_t connection, double now_ms) {
    const auto it = connections_.find(connection);
    if (it == connections_.end()) return;
    Connection& c = it->second;
    if (c.episode.active) {
        c.episode.lost = c.late;
        finish_episode(c, now_ms);
    }
    connections_.erase(it);
}

void NetworkAnalyzer::router_reply(double sent_ms, std::optional<double> response_ms) {
    router_.push_back({ sent_ms, response_ms });
    while (!router_.empty() && sent_ms - router_.front().sent_ms > KEEP_ROUTER_MS) router_.pop_front();
    if (!counting_) return;
    if (response_ms) {
        router_all_.add(*response_ms);
        router_max_ms_ = std::max(router_max_ms_, *response_ms);
    } else {
        ++router_no_replies_;
    }
}

void NetworkAnalyzer::judge_place(Waiting& waiting) const {
    // 遅れる前の、ルーターの普段の応答
    std::vector<double> usual;
    size_t asked = 0;
    for (auto it = router_.rbegin(); it != router_.rend() && asked < RECENT_ROUTER_REPLIES; ++it) {
        if (it->sent_ms >= waiting.start_ms) continue;
        ++asked;
        if (it->response_ms) usual.push_back(*it->response_ms);
    }
    if (usual.size() < MIN_ROUTER_REPLIES || usual.size() * 2 < asked) return; // もともと、ほとんど応答しないルーター
    const double usual_ms = median_of(std::move(usual));
    waiting.event.router_usual_ms = usual_ms;

    const double slow_ms = std::max(usual_ms + threshold_ms_ / 2.0, SLOW_ROUTER_MS);
    size_t sent = 0;
    size_t slow = 0;
    std::optional<double> slowest;
    for (const RouterReply& r : router_) {
        if (r.sent_ms < waiting.start_ms || r.sent_ms > waiting.end_ms) continue;
        ++sent;
        if (!r.response_ms || *r.response_ms >= slow_ms) ++slow;
        if (r.response_ms) slowest = std::max(slowest.value_or(0.0), *r.response_ms);
    }
    if (sent == 0) return;
    waiting.event.router_ms = slowest;
    waiting.event.place = slow * 2 >= sent ? NetworkPlace::InsideHome : NetworkPlace::OutsideHome;
}

void NetworkAnalyzer::settle(double now_ms, bool everything) {
    for (auto it = waiting_.begin(); it != waiting_.end();) {
        if (!everything && it->ready_ms > now_ms) {
            ++it;
            continue;
        }
        judge_place(*it);
        found_.push_back({ it->start_ms, std::move(it->event) });
        it = waiting_.erase(it);
    }
}

void NetworkAnalyzer::tick(double now_ms) {
    start_period(now_ms);
    for (auto& [id, c] : connections_) {
        const Episode& e = c.episode;
        if (!e.active) continue;
        if (now_ms - e.end_ms >= JOIN_WITHIN_MS) {
            finish_episode(c, now_ms);
        } else if (e.end_ms - e.start_ms >= LONGEST_EPISODE_MS) {
            c.muted = c.late;
            finish_episode(c, now_ms);
        }
    }
    settle(now_ms, false);
}

void NetworkAnalyzer::finish(double now_ms) {
    for (auto& [id, c] : connections_) finish_episode(c, now_ms);
    connections_.clear();
    settle(now_ms, true);
}

std::vector<NetworkAnalyzer::Found> NetworkAnalyzer::take_found() {
    std::vector<Found> out;
    out.swap(found_);
    return out;
}

bool NetworkAnalyzer::is_target(uint32_t connection) const {
    const auto it = connections_.find(connection);
    return it != connections_.end() && it->second.target;
}

bool NetworkAnalyzer::has_target() const {
    return std::any_of(connections_.begin(), connections_.end(), [](const auto& c) { return c.second.target; });
}

bool NetworkAnalyzer::watch_closely() const {
    return std::any_of(connections_.begin(), connections_.end(), [](const auto& c) { return c.second.almost_late; });
}

void NetworkAnalyzer::clear_totals(double now_ms) {
    all_.clear();
    max_ms_ = 0.0;
    stopped_max_ms_.reset();
    resent_ = 0;
    router_all_.clear();
    router_max_ms_ = 0.0;
    router_no_replies_ = 0;
    totals_start_ms_ = now_ms;
    done_periods_.clear();
    period_all_.clear();
    period_ = Period{};
    period_.start_ms = now_ms;
}

void NetworkAnalyzer::start_period(double now_ms) {
    if (now_ms - period_.start_ms < PERIOD_MS) return;
    if (period_all_.count() > 0 && done_periods_.size() < MAX_PERIODS) {
        period_.usual_ms = period_all_.median();
        done_periods_.push_back(period_);
    }
    period_all_.clear();
    period_ = Period{};
    period_.start_ms = totals_start_ms_ + std::floor((now_ms - totals_start_ms_) / PERIOD_MS) * PERIOD_MS;
}

NetworkSummary NetworkAnalyzer::totals() const {
    NetworkSummary out;
    out.usual_ms = all_.median();
    out.max_ms = max_ms_;
    out.stopped_max_ms = stopped_max_ms_;
    out.responses = all_.count();
    out.resent_packets = resent_;
    out.threshold_ms = threshold_ms_;
    out.router_replies = router_all_.count();
    out.router_no_replies = router_no_replies_;
    if (out.router_replies > 0) {
        out.router_usual_ms = router_all_.median();
        out.router_max_ms = router_max_ms_;
    }
    return out;
}

std::vector<NetworkAnalyzer::Period> NetworkAnalyzer::periods() const {
    std::vector<Period> out = done_periods_;
    if (period_all_.count() > 0) {
        out.push_back(period_);
        out.back().usual_ms = period_all_.median();
    }
    return out;
}

} // namespace stuttometer
