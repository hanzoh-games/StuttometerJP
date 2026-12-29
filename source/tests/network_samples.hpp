#pragma once

// 検査に使う、作り物の通信の遅延と中断。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/internal/network_report.hpp"

#include <utility>
#include <vector>

namespace stuttometer::test {

inline NetworkEvent network_sample(double response_ms, double lasted_ms, NetworkPlace place) {
    NetworkEvent e;
    e.response_ms = response_ms;
    e.usual_ms = 58.0;
    e.threshold_ms = 150.0;
    e.lasted_ms = lasted_ms;
    e.interruption = response_ms >= 1000.0;
    e.place = place;
    if (place != NetworkPlace::Unknown) {
        e.router_usual_ms = 0.8;
        e.router_ms = place == NetworkPlace::InsideHome ? 412.6 : 1.4;
    }
    // 返事は、始まる前は普段どおり。遅れた分は、最後にまとめて届く
    for (double at = -5000.0; at < 0.0; at += 50.0) e.responses.push_back({ at, 58.0 + static_cast<double>(e.responses.size() % 5) });
    const double shortest = lasted_ms - response_ms;
    for (double at = 0.0; at <= shortest; at += 50.0) e.responses.push_back({ at + response_ms, response_ms });
    if (e.responses.back().offset_ms < 0.0) e.responses.push_back({ response_ms, response_ms });
    return e;
}

// 画面と文に出る違いが、全部そろうように並べた物
inline std::vector<NetworkEvent> network_events() {
    std::vector<NetworkEvent> out;
    NetworkEvent e = network_sample(850.0, 1240.0, NetworkPlace::OutsideHome);
    e.resent_packets = 3;
    e.resend_timeouts = 1;
    out.push_back(e);

    out.push_back(network_sample(412.6, 412.6, NetworkPlace::InsideHome));
    out.push_back(network_sample(233.4, 5230.0, NetworkPlace::Unknown));

    e = network_sample(302.5, 302.5, NetworkPlace::OutsideHome); // 返事は普段どおりで、受け取るデータだけが欠けた
    e.stopped_ms = std::exchange(e.response_ms, 0.0);
    for (auto& r : e.responses) r.response_ms = 58.0;
    out.push_back(e);

    e = network_sample(232.1, 264.7, NetworkPlace::OutsideHome); // 返事も遅れたが、欠けていた時間の方が長い
    e.stopped_ms = 264.7;
    out.push_back(e);

    e = network_sample(12345.6, 60000.0, NetworkPlace::OutsideHome);
    e.stopped_ms = 5210.3; // 欠けもあったが、返事が来なかった時間の方が長い
    e.resent_packets = 1234;
    e.resend_timeouts = 12;
    out.push_back(e);

    e = network_sample(7321.4, 7321.4, NetworkPlace::InsideHome); // 家のルーターも応答しないまま、接続が切れた
    e.connection_lost = true;
    e.router_ms.reset();
    e.resent_packets = 5;
    e.resend_timeouts = 5;
    out.push_back(e);

    e = network_sample(903.4, 903.4, NetworkPlace::OutsideHome); // 受け取るデータが欠けたまま、接続が切れた
    e.stopped_ms = std::exchange(e.response_ms, 0.0);
    for (auto& r : e.responses) r.response_ms = 58.0;
    e.connection_lost = true;
    e.interruption = true;
    out.push_back(e);

    e = network_sample(410.0, 410.0, NetworkPlace::Unknown); // 短くても、切れた時は中断
    e.connection_lost = true;
    e.interruption = true;
    out.push_back(e);
    return out;
}

inline std::vector<DiagnosticReport> network_reports() {
    std::vector<DiagnosticReport> out;
    for (NetworkEvent& e : network_events()) {
        NetworkReportInput input;
        input.event = std::move(e);
        input.start_qpc = 10'000'000ull * (out.size() + 1);
        input.start_utc = "2026-12-28T12:47:53.204Z";
        input.qpc_frequency = 10'000'000;
        input.target_pid = 46768;
        input.target_process = "PathOfExileSteam.exe";
        out.push_back(make_network_report(std::move(input)));
    }
    return out;
}

} // namespace stuttometer::test
