// 通信の遅延と中断の記録の検査。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 本物の通信は使わない。ゲームの接続と家のルーターを作り物で動かして、
// 遅延・中断・データの欠け・切断を1件ずつ見つけるか、家の中と外を分けられるか、記録してはいけない時に記録しないかを確かめる。

#include "network_samples.hpp"
#include "test_common.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/network_monitor.hpp"
#include "stuttometer/session_benchmark.hpp"
#include "stuttometer/ui_text.hpp"
#include "stuttometer/internal/network_analyzer.hpp"
#include "stuttometer/internal/network_report.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <nlohmann/json.hpp>

using namespace stuttometer;

namespace {

std::string text_of(const NetworkEvent& e) {
    std::ostringstream s;
    s << (e.interruption ? "中断" : "遅延") << " 応答 " << e.response_ms << " 受信停止 " << e.stopped_ms << " 普段 " << e.usual_ms << " 続いた時間 " << e.lasted_ms
      << " 再送 " << e.resent_packets << " 時間切れ " << e.resend_timeouts << (e.connection_lost ? " 切断" : "") << " 場所 " << network_place_to_string(e.place)
      << " ルーター " << e.router_ms.value_or(-1.0) << " (普段 " << e.router_usual_ms.value_or(-1.0) << ") 点 " << e.responses.size();
    return s.str();
}

bool near_to(double value, double expected, double margin) { return std::abs(value - expected) <= margin; }

// 作り物の接続。10ミリ秒ごとに進める
struct Fake {
    static constexpr double STEP = 10.0;

    explicit Fake(double threshold = 150.0, uint32_t first_number = 1000) : analyzer(threshold), una(first_number), next(first_number), received(first_number) {}

    NetworkAnalyzer analyzer;
    uint32_t id{1};
    double now{0.0};
    double rtt{60.0};
    double send_every{50.0};
    double receive_every{50.0};
    // 送った時刻 → 返事が届く時刻(ふつうは、送った時刻 + rtt)
    std::function<double(double)> reply_at;
    std::function<std::optional<double>(double)> router = [](double) { return std::optional<double>(0.8); };
    bool readable_numbers{true}; // 送った番号を読めるか
    bool data{true};
    bool alive{true};

    uint32_t una, next, received;
    uint64_t bytes_out{0}, bytes_in{0};
    uint32_t resent{0}, timeouts{0}, samples{0}, last_rtt{0};
    std::optional<uint32_t> waiting{0};
    struct Sent { uint32_t end; double at; };
    std::deque<Sent> flying;
    double next_send{0.0}, next_receive{0.0}, next_ask{0.0};
    std::vector<NetworkAnalyzer::Found> found;

    void step(bool read = true) {
        now += STEP;
        if (alive && now >= next_send) {
            next += 100;
            bytes_out += 100;
            flying.push_back({ next, now });
            next_send = now + send_every;
        }
        while (!flying.empty()) {
            const double at = reply_at ? reply_at(flying.front().at) : flying.front().at + rtt;
            if (at > now) break;
            una = flying.front().end;
            last_rtt = static_cast<uint32_t>(std::lround(now - flying.front().at));
            ++samples;
            flying.pop_front();
        }
        if (alive && now >= next_receive) {
            if (waiting.value_or(0) == 0) received += 200;
            else *waiting += 200;
            bytes_in += 200;
            next_receive = now + receive_every;
        }
        if (now >= next_ask) {
            analyzer.router_reply(now, router(now));
            next_ask = now + (analyzer.watch_closely() ? 100.0 : 1000.0);
        }
        if (read && alive) analyzer.read(id, now, reading());
        if (read) analyzer.tick(now);
        for (auto& f : analyzer.take_found()) found.push_back(std::move(f));
    }

    [[nodiscard]] NetworkAnalyzer::Reading reading() const {
        NetworkAnalyzer::Reading r;
        if (data) r.data = NetworkAnalyzer::Reading::Data{ readable_numbers ? una : 7u, readable_numbers ? next : 7u, received, bytes_out, bytes_in };
        r.path = NetworkAnalyzer::Reading::Path{ resent, timeouts, samples, last_rtt, static_cast<uint32_t>(std::lround(rtt)) };
        r.waiting_bytes = waiting;
        return r;
    }

    void run_to(double ms) { while (now < ms) step(); }
    // from から to までに送ったデータの返事が、to + rtt にまとめて届く(その間、通信が止まっていた)
    void stop_between(double from, double to) {
        reply_at = [this, from, to](double sent) {
            const double arrives = sent + rtt;
            return arrives >= from && arrives < to ? to : arrives;
        };
    }
    const NetworkEvent& only(const char* what) {
        std::string all;
        for (const auto& f : found) all += "\n    " + std::to_string(f.start_ms) + " " + text_of(f.event);
        STUTTO_ASSERT_MSG(found.size() == 1, std::string(what) + ": " + std::to_string(found.size()) + "件" + all);
        std::cout << "  " << what << ": " << text_of(found[0].event) << "\n";
        return found[0].event;
    }
    void nothing(const char* what) {
        STUTTO_ASSERT_MSG(found.empty(), std::string(what) + ": " + std::to_string(found.size()) + "件 " + (found.empty() ? "" : text_of(found[0].event)));
        std::cout << "  " << what << ": 記録なし\n";
    }
};

// 通信が 20秒の所で lasted ミリ秒止まる
Fake stopped(double lasted, std::function<std::optional<double>(double)> router = {}) {
    Fake f;
    f.stop_between(20000.0, 20000.0 + lasted);
    if (router) f.router = std::move(router);
    f.run_to(25000.0 + lasted);
    return f;
}

// ---------------------------------------------------------------------------------------------

void test_calm() {
    std::cout << "[TEST] a calm connection is measured, and nothing is recorded\n";
    Fake f;
    f.run_to(4000.0);
    STUTTO_ASSERT(!f.analyzer.has_target());
    f.run_to(20000.0);
    STUTTO_ASSERT(f.analyzer.is_target(1) && !f.analyzer.watch_closely());
    f.nothing("落ち着いた通信");
    const NetworkSummary s = f.analyzer.totals();
    STUTTO_ASSERT_MSG(near_to(s.usual_ms, 60.0, 1.0) && near_to(s.max_ms, 60.0, 15.0) && s.responses > 200, std::to_string(s.usual_ms) + " " + std::to_string(s.max_ms));
    STUTTO_ASSERT(s.router_usual_ms && s.router_replies >= 19 && s.router_no_replies == 0);
    STUTTO_ASSERT(s.stopped_max_ms == 0.0); // 調べていて、1度も停止していない

    // 設定の値より小さい遅れ(100ミリ秒)は、記録しない
    f.stop_between(20000.0, 20100.0);
    f.run_to(24000.0);
    f.nothing("100ミリ秒の遅れ");
    STUTTO_ASSERT(f.analyzer.totals().max_ms > 120.0);
}

void test_place() {
    std::cout << "[TEST] inside or outside the home\n";
    const auto during = [](double at) { return at >= 19900.0 && at <= 20900.0; };
    const NetworkEvent outside = stopped(600.0).only("家の外");
    STUTTO_ASSERT(!outside.interruption && outside.late_reply() && !outside.missing_received_data() && !outside.mainly_stopped() && !outside.connection_lost);
    STUTTO_ASSERT(near_to(outside.response_ms, 650.0, 30.0) && near_to(outside.usual_ms, 60.0, 6.0) && near_to(outside.lasted_ms, 650.0, 40.0));
    STUTTO_ASSERT(outside.place == NetworkPlace::OutsideHome && near_to(outside.router_usual_ms.value(), 0.8, 0.1) && near_to(outside.router_ms.value(), 0.8, 0.1));
    STUTTO_ASSERT(outside.threshold_ms == 150.0);

    const NetworkEvent slow = stopped(600.0, [&](double at) { return std::optional<double>(during(at) ? 300.0 : 1.2); }).only("家の中(ルーターも遅い)");
    STUTTO_ASSERT(slow.place == NetworkPlace::InsideHome && near_to(slow.router_ms.value(), 300.0, 0.1));
    const NetworkEvent silent = stopped(600.0, [&](double at) { return during(at) ? std::nullopt : std::optional<double>(1.2); }).only("家の中(ルーターが応答しない)");
    STUTTO_ASSERT(silent.place == NetworkPlace::InsideHome && !silent.router_ms && silent.router_usual_ms);
    const NetworkEvent unknown = stopped(600.0, [](double) { return std::nullopt; }).only("もともと応答しないルーター");
    STUTTO_ASSERT(unknown.place == NetworkPlace::Unknown && !unknown.router_ms && !unknown.router_usual_ms);
    // ときどき応答しないだけのルーターは、家の中のせいにしない
    int count = 0;
    const NetworkEvent some = stopped(600.0, [&](double) { return ++count % 4 == 0 ? std::nullopt : std::optional<double>(2.0); }).only("ときどき応答しないルーター");
    STUTTO_ASSERT(some.place == NetworkPlace::OutsideHome);
}

void test_start_time_and_graph() {
    std::cout << "[TEST] start time, joined delays and the values for the graph\n";
    Fake f = stopped(600.0);
    // 返事が来なくなる前に送ったデータが、遅れの始まり
    STUTTO_ASSERT_MSG(near_to(f.found[0].start_ms, 19940.0, 30.0), std::to_string(f.found[0].start_ms));
    const auto& points = f.found[0].event.responses;
    STUTTO_ASSERT(points.size() > 90 && points.size() <= 200);
    STUTTO_ASSERT(near_to(points.front().offset_ms, -5000.0, 60.0) && points.back().offset_ms > 1000.0);
    const auto longest = std::max_element(points.begin(), points.end(), [](auto& a, auto& b) { return a.response_ms < b.response_ms; });
    STUTTO_ASSERT(near_to(longest->response_ms, f.found[0].event.response_ms, 1.0) && near_to(longest->offset_ms, 650.0, 40.0));

    // 1秒以内に続けて起きた物は、1件にまとめる
    Fake joined;
    joined.reply_at = [](double sent) {
        const double at = sent + 60.0;
        return at >= 20000.0 && at < 20400.0 ? 20400.0 : at >= 21000.0 && at < 21500.0 ? 21500.0 : at;
    };
    joined.run_to(26000.0);
    const NetworkEvent one = joined.only("0.6秒あけて2回");
    STUTTO_ASSERT(near_to(one.response_ms, 550.0, 30.0) && near_to(one.lasted_ms, 1550.0, 60.0));
    // 3秒あいた時は、2件
    Fake apart;
    apart.reply_at = [](double sent) {
        const double at = sent + 60.0;
        return at >= 20000.0 && at < 20400.0 ? 20400.0 : at >= 23400.0 && at < 23900.0 ? 23900.0 : at;
    };
    apart.run_to(28000.0);
    STUTTO_ASSERT(apart.found.size() == 2 && apart.found[0].start_ms < apart.found[1].start_ms);

    // 記録している途中で止めた時も、続いている遅れを残す
    Fake cut;
    cut.stop_between(20000.0, 30000.0);
    cut.run_to(20700.0);
    cut.nothing("まだ終わっていない遅れ");
    cut.analyzer.finish(cut.now);
    for (auto& x : cut.analyzer.take_found()) cut.found.push_back(x);
    STUTTO_ASSERT(near_to(cut.only("途中で止めた時").response_ms, 760.0, 40.0));
}

void test_interruptions() {
    std::cout << "[TEST] interruptions, lost data and lost connections\n";
    {
        Fake f;
        f.stop_between(20000.0, 23000.0);
        f.run_to(20300.0);
        f.resent += 1; f.timeouts += 1;
        f.run_to(21000.0);
        f.resent += 2; f.timeouts += 1;
        f.run_to(28000.0);
        const NetworkEvent e = f.only("3秒止まった");
        STUTTO_ASSERT(e.interruption && near_to(e.response_ms, 3050.0, 40.0) && e.resent_packets == 3 && e.resend_timeouts == 2);
        STUTTO_ASSERT(f.analyzer.totals().resent_packets == 3 && near_to(f.analyzer.totals().max_ms, 3050.0, 40.0));
        STUTTO_ASSERT_MSG(near_to(f.analyzer.totals().usual_ms, 60.0, 1.0), std::to_string(f.analyzer.totals().usual_ms));
    }
    {
        Fake f; // 送ったデータの返事は普段どおりで、受け取るデータの途中だけが欠けた
        f.run_to(20000.0);
        f.waiting = 200;
        f.run_to(20300.0);
        f.received += *f.waiting;
        f.waiting = 0;
        f.run_to(24000.0);
        const NetworkEvent e = f.only("受け取るデータの欠け");
        STUTTO_ASSERT(!e.interruption && !e.late_reply() && e.response_ms == 0.0 && e.mainly_stopped() && near_to(e.stopped_ms, 300.0, 30.0));
        STUTTO_ASSERT(e.place == NetworkPlace::OutsideHome);
        // 集計でも、返事が来るまでの時間と混ぜない
        const NetworkSummary s = f.analyzer.totals();
        STUTTO_ASSERT(near_to(s.max_ms, 60.0, 15.0) && near_to(s.stopped_max_ms.value(), 300.0, 30.0) && near_to(s.longest_ms(), 300.0, 30.0));
        STUTTO_ASSERT(f.analyzer.periods()[0].stopped_max_ms == s.stopped_max_ms);
        f.analyzer.clear_totals(f.now);
        STUTTO_ASSERT(!f.analyzer.totals().stopped_max_ms);
        f.step();
        STUTTO_ASSERT(f.analyzer.totals().stopped_max_ms == 0.0);
    }
    for (const bool longer : { true, false }) {
        Fake f; // 返事の遅れと、受け取るデータの欠けが、同時に起きた。長かった方の名前にする
        f.stop_between(20000.0, 20250.0);
        f.run_to(20000.0);
        f.waiting = 200;
        f.run_to(longer ? 20500.0 : 20200.0);
        f.received += *f.waiting;
        f.waiting = 0;
        f.run_to(24000.0);
        const NetworkEvent e = f.only(longer ? "返事も遅れたが、欠けの方が長い" : "欠けもあったが、返事の遅れの方が長い");
        STUTTO_ASSERT(e.late_reply() && near_to(e.response_ms, 300.0, 30.0) && e.mainly_stopped() == longer);
        STUTTO_ASSERT(!longer ? !e.missing_received_data() && near_to(e.longest_ms(), 300.0, 30.0) // 短い欠けは、遅延に数えない
                              : e.missing_received_data() && near_to(e.stopped_ms, 500.0, 30.0) && e.longest_ms() == e.stopped_ms);
        STUTTO_ASSERT(near_to(f.analyzer.totals().max_ms, 300.0, 30.0) && near_to(f.analyzer.totals().stopped_max_ms.value(), longer ? 500.0 : 200.0, 30.0));
    }
    {
        Fake f; // 受け取るデータが欠けたまま、接続が切れた(返事は普段どおり)
        f.run_to(20000.0);
        f.waiting = 200;
        f.run_to(20500.0);
        f.alive = false;
        f.analyzer.closed(1, f.now);
        f.run_to(23000.0);
        const NetworkEvent e = f.only("欠けたまま切れた");
        STUTTO_ASSERT(e.interruption && e.connection_lost && e.mainly_stopped() && !e.late_reply() && near_to(e.stopped_ms, 500.0, 40.0));
        for (const auto& r : e.responses) STUTTO_ASSERT_MSG(r.response_ms < 100.0, "欠けた時間を、返事の時間としてグラフに入れない");
    }
    {
        Fake f; // 欠けを読めない時は、0 ではなく、空
        f.waiting.reset();
        f.run_to(21000.0);
        STUTTO_ASSERT(f.analyzer.has_target() && !f.analyzer.totals().stopped_max_ms && !f.analyzer.periods()[0].stopped_max_ms);
    }
    {
        Fake f; // 欠けが続いていても、途中までゲームに渡せていれば、止まっていない
        f.run_to(20000.0);
        for (int i = 0; i < 20; ++i) {
            f.waiting = 200;
            f.received += 200;
            f.run_to(f.now + 100.0);
        }
        f.waiting = 0;
        f.run_to(25000.0);
        f.nothing("すぐに埋まる欠けのくり返し");
    }
    {
        Fake f; // 返事が来ないまま、接続が切れた
        f.stop_between(20000.0, 90000.0);
        f.run_to(20500.0);
        f.alive = false;
        f.analyzer.closed(1, f.now);
        f.run_to(23000.0);
        const NetworkEvent e = f.only("0.5秒で切れた");
        STUTTO_ASSERT(e.interruption && e.connection_lost && near_to(e.response_ms, 550.0, 40.0));
        STUTTO_ASSERT(near_to(e.responses.back().response_ms, e.response_ms, 0.1)); // グラフに、来なかった返事も入れる
    }
}

void test_not_recorded() {
    std::cout << "[TEST] what must not be recorded\n";
    {
        Fake f; // エリアの移動: 前の接続が閉じて、新しい接続につながる
        f.run_to(20000.0);
        f.analyzer.closed(1, f.now);
        f.id = 2;
        f.una = f.next = f.received = 5;
        f.flying.clear();
        f.resent = f.timeouts = f.samples = 0;
        f.stop_between(20100.0, 20900.0); // つながった直後の遅れは、まだ対象ではない
        f.run_to(40000.0);
        STUTTO_ASSERT(!f.analyzer.is_target(1) && f.analyzer.is_target(2));
        f.nothing("エリアの移動");
    }
    {
        Fake f; // ダウンロードなど、受け取るだけの接続
        f.send_every = 1.0e9;
        f.run_to(30000.0);
        STUTTO_ASSERT(!f.analyzer.has_target());
        f.nothing("受け取るだけの接続");
    }
    {
        Fake f; // サーバーから何も届かないだけの時(読み込み中など)
        f.run_to(20000.0);
        f.receive_every = 1.0e9;
        f.next_receive = 1.0e9;
        f.run_to(26000.0);
        f.nothing("何も届かないだけ");
        f.send_every = 1.0e9; // ゲームが何も送らない時
        f.next_send = 1.0e9;
        f.run_to(32000.0);
        f.nothing("何も送らないだけ");
    }
    for (const double stop : { 300.0, 800.0, 1900.0, 5000.0, 3600000.0 }) {
        Fake f; // PC の動作が止まって、値を読めなかった時・スリープの後
        f.run_to(20000.0);
        const double until = f.now + stop;
        if (stop > 60000.0) { f.now = until; f.next_send = until; f.next_receive = until; f.next_ask = until; f.flying.clear(); f.una = f.next; }
        while (f.now < until) f.step(false);
        f.run_to(f.now + 8000.0);
        f.nothing(("値を読めなかった " + std::to_string(static_cast<int>(stop)) + " ミリ秒").c_str());
    }
    {
        Fake f; // ゲームの画面が手前に無い間
        f.stop_between(20000.0, 20800.0);
        f.run_to(19000.0);
        const uint64_t before = f.analyzer.totals().responses;
        f.analyzer.set_counting(false);
        f.run_to(23000.0);
        f.nothing("手前に無い間の遅れ");
        STUTTO_ASSERT(f.analyzer.totals().responses == before && f.analyzer.totals().max_ms < 100.0);
        f.analyzer.set_counting(true);
        f.stop_between(24000.0, 24800.0);
        f.run_to(28000.0);
        (void)f.only("手前に戻った後の遅れ");
    }
    {
        Fake f; // 手前に無い間に始まって、続いたまま手前に来た時は、記録する
        f.stop_between(20000.0, 21500.0);
        f.run_to(19900.0);
        f.analyzer.set_counting(false);
        f.run_to(20800.0);
        f.analyzer.set_counting(true);
        f.run_to(25000.0);
        STUTTO_ASSERT(near_to(f.only("続いたまま手前に来た時").response_ms, 1550.0, 40.0));
    }
}

void test_long_and_odd() {
    std::cout << "[TEST] long delays, numbers that wrap around, and values that cannot be read\n";
    {
        Fake f; // 返事が3分来ない。60秒で区切り、元に戻るまで、次の1件を作らない
        f.stop_between(20000.0, 200000.0);
        f.run_to(190000.0);
        const NetworkEvent e = f.only("3分止まった");
        STUTTO_ASSERT(e.interruption && near_to(e.response_ms, 60000.0, 100.0));
        f.stop_between(20000.0, 200000.0);
        f.run_to(210000.0);
        STUTTO_ASSERT(f.found.size() == 1);
        f.stop_between(230000.0, 230500.0);
        f.run_to(235000.0);
        STUTTO_ASSERT_MSG(f.found.size() == 2 && !f.found[1].event.interruption, std::to_string(f.found.size()));
    }
    {
        Fake f; // 遠いサーバーに変わって、ずっと遅いまま。初めの1件だけで、普段の時間が新しくなる
        f.reply_at = [](double sent) { return sent + (sent < 20000.0 ? 60.0 : 320.0); };
        f.run_to(80000.0);
        const NetworkEvent e = f.only("ずっと遅いまま");
        STUTTO_ASSERT(near_to(e.response_ms, 320.0, 20.0) && e.lasted_ms < 15000.0);
    }
    {
        Fake f(150.0, 0xFFFFFFFFu - 25000u); // 番号が一周する時
        f.stop_between(20000.0, 20600.0);
        f.run_to(30000.0);
        STUTTO_ASSERT(near_to(f.only("番号が一周する").response_ms, 650.0, 30.0));
    }
    for (const bool data : { true, false }) {
        Fake f; // 送った番号が読めない時は、Windows が測った往復の時間を使う
        f.readable_numbers = false;
        f.data = data;
        f.reply_at = [](double sent) { return sent + (sent >= 20000.0 && sent < 20400.0 ? 460.0 : 60.0); };
        f.run_to(26000.0);
        STUTTO_ASSERT(near_to(f.only(data ? "番号が動かない" : "番号を読めない").response_ms, 460.0, 20.0));
    }
    {
        Fake f; // 送り直しの間に、番号が戻って見える時
        f.stop_between(20000.0, 20600.0);
        f.run_to(20200.0);
        const uint32_t real = f.next;
        f.next = f.una + 100;
        f.step();
        f.next = real;
        f.run_to(25000.0);
        STUTTO_ASSERT(near_to(f.only("番号が戻る").response_ms, 650.0, 30.0));
    }
    {
        Fake f; // 値がおかしい時(返事の番号が、送った番号より先)
        f.run_to(20000.0);
        const uint32_t real = f.una;
        f.una = f.next + 5000;
        f.step();
        f.una = real;
        f.run_to(25000.0);
        f.nothing("おかしい値");
    }
    {
        Fake f(1000.0); // 設定の値を変えた時
        f.stop_between(20000.0, 20900.0);
        f.run_to(25000.0);
        f.nothing("1000ミリ秒からの設定で、0.9秒の遅れ");
        f.stop_between(26000.0, 27300.0);
        f.run_to(30000.0);
        STUTTO_ASSERT(f.only("1000ミリ秒からの設定で、1.3秒の遅れ").threshold_ms == 1000.0);
    }
}

void test_periods() {
    std::cout << "[TEST] values of every five minutes\n";
    Fake f;
    f.reply_at = [](double sent) { return sent + (sent < 300000.0 ? 60.0 : 90.0); };
    f.analyzer.clear_totals(0.0);
    f.run_to(720000.0);
    const auto periods = f.analyzer.periods();
    STUTTO_ASSERT(periods.size() == 3);
    for (size_t i = 0; i < 3; ++i) STUTTO_ASSERT_MSG(near_to(periods[i].start_ms, static_cast<double>(i) * 300000.0, 1.0), std::to_string(periods[i].start_ms));
    STUTTO_ASSERT(near_to(periods[0].usual_ms, 60.0, 1.0));
    // 記録を消去した時は、初めから数え直す
    f.analyzer.clear_totals(f.now);
    STUTTO_ASSERT(f.analyzer.periods().empty() && f.analyzer.totals().responses == 0 && f.analyzer.has_target());
    f.run_to(f.now + 1000.0);
    STUTTO_ASSERT(f.analyzer.periods().size() == 1 && near_to(f.analyzer.periods()[0].start_ms, 720000.0, 1.0));
}

// ---------------------------------------------------------------------------------------------
// 測る所の全体(本物の時間で動かす。Windows の値とルーターは作り物)
// ---------------------------------------------------------------------------------------------

double clock_ms() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

struct FakeSource final : NetworkSource {
    explicit FakeSource(uint32_t enable_error) : enable_error_(enable_error), started_(clock_ms()) {}

    std::vector<TcpConnection> connections(uint32_t pid) override {
        ++listed;
        std::vector<TcpConnection> out;
        if (pid != 4321) return out;
        TcpConnection c;
        c.local_port = 5000;
        out.push_back(c); // ゲームサーバー
        c.local_port = 5001;
        out.push_back(c); // 何も流れない接続
        return out;
    }
    Enabled enable(const TcpConnection&) override {
        Enabled e;
        if (enable_error_ != 0) e.error = enable_error_;
        else e.data = e.path = e.received = true;
        return e;
    }
    uint32_t read(const TcpConnection& c, const Enabled&, bool everything, NetworkAnalyzer::Reading& out) override {
        out = {};
        const double t = clock_ms() - started_;
        const uint32_t sent = c.local_port == 5000 ? static_cast<uint32_t>(t / 50.0) : 0;
        // 返事は 40ミリ秒後。STOPPED_AT の所で 500ミリ秒止まる
        const double answered = t >= STOPPED_AT && t < STOPPED_AT + 500.0 ? STOPPED_AT : t;
        const uint32_t replied = c.local_port == 5000 ? static_cast<uint32_t>(std::max(0.0, answered - 40.0) / 50.0) : 0;
        out.data = NetworkAnalyzer::Reading::Data{ 1000 + replied * 10, 1000 + sent * 10, 500 + sent * 20, sent * 10ull, sent * 20ull };
        if (everything) {
            out.path = NetworkAnalyzer::Reading::Path{ t >= STOPPED_AT + 200.0 ? 2u : 0u, 0, replied, 40, 40 };
            out.waiting_bytes = 0;
        }
        return 0;
    }
    uint32_t router_for(const TcpConnection& c) override { return c.local_port == 5000 ? 1 : 2; }
    std::optional<double> ask_router(uint32_t router) override {
        ++asked;
        wrong_router = wrong_router || router != 1;
        return 0.7;
    }

    // 対象になるまで5秒と、ルーターの普段の応答が分かるまで(1秒に1回の信号を5回)より後
    static constexpr double STOPPED_AT = 10700.0;
    static inline std::atomic<int> listed{0}, asked{0};
    static inline std::atomic<bool> wrong_router{false};
    uint32_t enable_error_;
    double started_;
};

void test_monitor() {
    std::cout << "[TEST] the monitor, with a fake connection in real time\n";
    std::ostringstream log, errors;
    auto* old_out = std::cout.rdbuf(log.rdbuf());
    auto* old_err = std::cerr.rdbuf(errors.rdbuf());
    std::string failed;
    const auto check = [&failed](bool ok, const std::string& what) { if (!ok) failed += "\n    " + what; };
    {
        const uint64_t qpc_before = [] { LARGE_INTEGER v{}; QueryPerformanceCounter(&v); return static_cast<uint64_t>(v.QuadPart); }();
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        const auto started = std::chrono::system_clock::now();
        NetworkMonitor measured(150.0, std::make_unique<FakeSource>(0u));
        NetworkMonitor refused(150.0, std::make_unique<FakeSource>(5u)); // 管理者の許可が無い時と同じ
        NetworkMonitor idle(150.0, std::make_unique<FakeSource>(0u));    // 対象が見つからない時
        measured.set_target(4321);
        refused.set_target(4321);
        std::vector<NetworkMonitor::Event> events;
        while (std::chrono::system_clock::now() - started < std::chrono::milliseconds(13000)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            for (auto& e : measured.take_events()) events.push_back(std::move(e));
        }
        const NetworkSummary s = measured.summary();
        const double before_stop = clock_ms();
        measured.stop();
        refused.stop();
        idle.stop();
        check(clock_ms() - before_stop < 1500.0, "止めるのに時間がかかる: " + std::to_string(clock_ms() - before_stop));
        check(events.size() == 1, "件数 " + std::to_string(events.size()));
        if (events.size() == 1) {
            const auto& e = events[0];
            check(e.target_pid == 4321 && !e.event.interruption && near_to(e.event.response_ms, 530.0, 60.0), text_of(e.event));
            check(e.event.place == NetworkPlace::OutsideHome && e.event.resent_packets == 2, text_of(e.event));
            const double qpc_ms = static_cast<double>(e.start_qpc - qpc_before) * 1000.0 / static_cast<double>(frequency.QuadPart);
            check(near_to(qpc_ms, FakeSource::STOPPED_AT - 30.0, 80.0), "始まりの時刻 " + std::to_string(qpc_ms));
            const auto expected = started + std::chrono::milliseconds(static_cast<int>(FakeSource::STOPPED_AT) - 30);
            const std::string low = utc_time_text(expected - std::chrono::milliseconds(80));
            const std::string high = utc_time_text(expected + std::chrono::milliseconds(80));
            check(low <= e.start_utc && e.start_utc <= high, "始まりの時刻 " + e.start_utc + " (" + low + " から " + high + ")");
        }
        check(s.status == NetworkStatus::Measured && s.connections_found == 2 && s.connections_measured == 1 && !s.by_round_trip_samples, "測れた接続の数");
        check(s.stopped_max_ms == 0.0 && s.periods.size() == 1 && s.periods[0].stopped_max_ms == 0.0, "受信停止時間の集計");
        check(near_to(s.usual_ms, 40.0, 3.0) && s.max_ms > 480.0 && s.responses > 20 && s.periods.size() == 1, "集計 " + std::to_string(s.usual_ms));
        check(s.router_usual_ms.has_value() && s.router_replies >= 2 && !FakeSource::wrong_router, "ルーター");
        check(FakeSource::asked < 40, "ルーターに送った信号の数 " + std::to_string(FakeSource::asked));
        check(s.reads > 500, "読んだ回数 " + std::to_string(s.reads));
        const NetworkSummary r = refused.summary();
        check(r.status == NetworkStatus::Failed && r.enable_error == 5 && r.connections_found == 2 && r.connections_measured == 0, "許可が無い時");
        check(idle.summary().status == NetworkStatus::GameNotFound && idle.take_events().empty(), "対象が見つからない時");
        check(log.str() == "[STUTTOMETER] Measuring the communication delay with the game server.\n", "知らせ " + log.str());
        std::ostringstream line;
        if (events.size() == 1) line << "  " << text_of(events[0].event) << " / " << events[0].start_utc << "\n";
        line << "  読んだ回数 " << s.reads << "、間があいた回数 " << s.late_reads << "、ルーターに送った信号 " << FakeSource::asked << "\n";
        std::cout.rdbuf(old_out);
        std::cout << line.str();
    }
    std::cout.rdbuf(old_out);
    std::cerr.rdbuf(old_err);
    STUTTO_ASSERT_MSG(failed.empty(), failed);
}

// ---------------------------------------------------------------------------------------------
// 記録の形と、画面の文
// ---------------------------------------------------------------------------------------------

void test_report_format() {
    std::cout << "[TEST] the saved form and the texts\n";
    const auto reports = test::network_reports();
    for (const auto& r : reports) {
        const nlohmann::json j = network_event_json(*r.network);
        STUTTO_ASSERT(r.trigger.source == TriggerSource::NETWORK && r.attribution == AttributionTag::NETWORK && r.diagnoses.size() == 1);
        STUTTO_ASSERT(j["kind"] == (r.network->interruption ? "interruption" : "delay"));
        STUTTO_ASSERT(r.diagnoses[0].hypothesis == (r.network->interruption ? "network_interruption" : "network_delay"));
        STUTTO_ASSERT(j["router_slowest_response_ms"].is_null() == !r.network->router_ms.has_value());
        STUTTO_ASSERT(j["response_times_offset_ms_and_response_ms"].size() == r.network->responses.size());
        // 返事が来るまでの時間と、受信が停止した時間は、別の名前で保存する。起きなかった方は null
        const NetworkEvent& e = *r.network;
        STUTTO_ASSERT(e.late_reply() ? j["response_ms"] == e.response_ms : j["response_ms"].is_null());
        STUTTO_ASSERT(e.missing_received_data() ? j["receiving_stopped_ms"] == e.stopped_ms : j["receiving_stopped_ms"].is_null());
        STUTTO_ASSERT(j["reply_was_late"] == e.late_reply() && j["received_data_was_missing"] == e.missing_received_data());
        STUTTO_ASSERT(r.trigger.duration_ms == std::max(e.response_ms, e.stopped_ms));
        const bool missing_text = r.diagnoses[0].summary.starts_with("Part of the data");
        STUTTO_ASSERT_MSG(missing_text == e.mainly_stopped(), r.diagnoses[0].summary);
        STUTTO_ASSERT((r.diagnoses[0].summary.find("connection to the game server was lost") != std::string::npos ||
                       r.diagnoses[0].summary.find("the connection was lost") != std::string::npos) == e.connection_lost);
        // 詳細の画面。長かった方が先で、どちらも自分の名前で表示する
        const auto lines = ui::report_lines(1, r);
        const auto row = [&lines](const char* label) {
            return std::find_if(lines.begin(), lines.end(), [&](const auto& line) { return line.label == tr(label); });
        };
        const auto response = row("detail.network_response"), stopped = row("detail.network_missing");
        const auto shown = [](double ms) { return i18n::number(ms, 1) + L" ms"; };
        STUTTO_ASSERT(response != lines.end() && (stopped != lines.end()) == e.missing_received_data());
        STUTTO_ASSERT(response->value.starts_with(shown(e.response_ms)) == e.late_reply());
        STUTTO_ASSERT(stopped == lines.end() || (stopped->value == shown(e.stopped_ms) && (stopped < response) == e.mainly_stopped()));
        for (const char* language : { "ja", "en" }) {
            STUTTO_ASSERT(i18n::set_language(language));
            const bool japanese = std::string_view(language) == "ja";
            const std::string& english = r.diagnoses[0].summary;
            const std::string full = utf16_to_utf8(i18n::generated("diag.", english));
            const std::string brief = utf16_to_utf8(i18n::generated("short.", english));
            STUTTO_ASSERT_MSG(i18n::generated_matches("diag.", english) && (japanese == (full != english)), english);
            STUTTO_ASSERT_MSG(!japanese || (brief.size() < full.size() / 2 && brief.find("ms") == std::string::npos), brief);
            if (japanese) std::cout << "  " << full << "\n    通知: " << brief << "\n";
        }
        STUTTO_ASSERT(i18n::set_language("ja"));
    }

    // 件数と、測った値
    SessionBenchmark b(10'000'000);
    b.retarget(46768);
    STUTTO_ASSERT(!b.get_summary(false).network);
    NetworkSummary totals;
    totals.status = NetworkStatus::Measured;
    totals.usual_ms = 58.0;
    totals.max_ms = 12345.6;
    totals.stopped_max_ms = 5210.3;
    totals.responses = 1000;
    totals.router_usual_ms = 0.8;
    totals.router_max_ms = 412.6;
    b.set_network(totals, b.network_generation());
    for (const auto& r : reports) b.ingest_report(r);
    BenchmarkSummary s = b.get_summary(false);
    STUTTO_ASSERT(s.network && s.network->delays == 5 && s.network->interruptions == 4);
    STUTTO_ASSERT(s.network->inside_home == 2 && s.network->outside_home == 5 && s.network->place_unknown == 2);
    STUTTO_ASSERT_MSG(s.stutters_detected == 0 && s.audio_glitches_detected == 0 && s.net_stall_ms == 0.0, "カクつきの件数に入れない");
    const nlohmann::json j = nlohmann::json::parse(s.to_json());
    STUTTO_ASSERT(j["network"]["status"] == "measured" && j["network"]["delays_recorded"] == 5 && j["network"]["recorded_by_place"]["outside_home"] == 5);
    STUTTO_ASSERT(j["network"]["slowest_response_ms"] == 12345.6 && j["network"]["longest_receiving_stopped_ms"] == 5210.3);
    const std::string text = s.to_markdown();
    for (const char* part : { "ゲームサーバーとの通信", "遅延: 5、中断: 4", "自宅内: 2、自宅外: 5、不明: 2", "| 12345.6 ms", "| 5210.3 ms" }) {
        STUTTO_ASSERT_MSG(text.find(part) != std::string::npos, std::string(part) + "\n" + text);
    }
    // 前の記録の集計が、消去した後に届いても、混ざらない
    const uint32_t old_generation = b.network_generation();
    b.reset();
    b.set_network(totals, old_generation);
    STUTTO_ASSERT(!b.get_summary(false).network);
    // 測れない時は、理由を書く
    for (const auto [status, part] : { std::pair{ NetworkStatus::Off, "通信遅延の検出を無効" }, std::pair{ NetworkStatus::AllApps, "「対象」でゲームを選択" },
                                       std::pair{ NetworkStatus::GameNotFound, "ゲームが見つかりません" }, std::pair{ NetworkStatus::NoConnection, "接続が見つかりません" },
                                       std::pair{ NetworkStatus::Failed, "エラー 5" } }) {
        NetworkSummary none;
        none.status = status;
        none.enable_error = status == NetworkStatus::Failed ? 5u : 0u;
        const std::string why = utf16_to_utf8(ui::network_not_measured(none));
        STUTTO_ASSERT_MSG(why.find(part) != std::string::npos, why);
        b.set_network(none, b.network_generation());
        STUTTO_ASSERT(b.get_summary(false).to_markdown().find(why) != std::string::npos);
        const nlohmann::json saved = nlohmann::json::parse(b.get_summary(false).to_json())["network"];
        STUTTO_ASSERT(saved["usual_response_ms"].is_null() && saved["longest_receiving_stopped_ms"].is_null() && saved["status"].get<std::string>() == network_status_to_string(status));
    }
    STUTTO_ASSERT(ui::network_not_measured(totals).empty());
}

} // namespace

int main() {
    int failed = 0;
    for (void (*test)() : { test_calm, test_place, test_start_time_and_graph, test_interruptions, test_not_recorded,
                            test_long_and_odd, test_periods, test_report_format, test_monitor }) {
        try {
            test();
        } catch (const std::exception&) {
            ++failed; // 何が違うかは、STUTTO_ASSERT が表示している
        }
    }
    if (failed != 0) {
        std::cerr << "FAILED: " << failed << "\n";
        return 1;
    }
    std::cout << "[PASS] network\n";
    return 0;
}
