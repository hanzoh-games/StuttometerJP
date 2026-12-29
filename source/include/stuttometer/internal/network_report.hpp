#pragma once

// 通信の遅延と中断を、カクつきと同じ一覧に並べ、同じファイルに保存できる形にする。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/correlator.hpp"
#include "stuttometer/network_event.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <string>

namespace stuttometer {

// 記録のファイルに書く時刻の形(世界標準時。例 2026-12-28T12:47:53.204Z)
[[nodiscard]] std::string utc_time_text(std::chrono::system_clock::time_point time);

struct NetworkReportInput {
    NetworkEvent event;
    uint64_t start_qpc{0};
    std::string start_utc;
    uint64_t qpc_frequency{0};
    uint32_t target_pid{0};
    std::string target_process;
    bool redact{false};
};

[[nodiscard]] DiagnosticReport make_network_report(NetworkReportInput input);

// 保存するファイルに書く形
[[nodiscard]] nlohmann::json network_event_json(const NetworkEvent& event);
[[nodiscard]] nlohmann::json network_summary_json(const NetworkSummary& summary);

} // namespace stuttometer
