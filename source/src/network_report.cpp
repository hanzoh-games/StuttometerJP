// 通信の遅延と中断を、カクつきと同じ一覧に並べ、同じファイルに保存できる形にする。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/internal/network_report.hpp"

#include <cmath>
#include <cstdio>
#include <ctime>

namespace stuttometer {

namespace {

[[nodiscard]] std::string ms_text(double ms) {
    char text[32]{};
    std::snprintf(text, sizeof(text), "%.1f", ms);
    return text;
}

[[nodiscard]] double rounded(double ms) noexcept { return std::round(ms * 10.0) / 10.0; }

[[nodiscard]] nlohmann::json rounded_or_null(const std::optional<double>& ms) {
    return ms ? nlohmann::json(rounded(*ms)) : nlohmann::json(nullptr);
}

// 画面では、言語ファイルの diag.net_… の型と照合して訳す
[[nodiscard]] std::string summary_text(const NetworkEvent& e) {
    const std::string took = ms_text(e.longest_ms()) + "ms";
    const std::string usual = " (usually " + ms_text(e.usual_ms) + "ms).";
    std::string text;
    if (e.mainly_stopped()) {
        text = "Part of the data from the game server was lost on the way, and ";
        text += e.connection_lost ? "the connection was lost after the game could not receive the data after it for " : "the game could not receive the data after it for ";
        text += took + ".";
    } else if (e.connection_lost) {
        text = "The connection to the game server was lost after no reply was received for " + took + usual;
    } else if (e.interruption) {
        text = "No reply was received from the game server for " + took + usual;
    } else {
        text = "It took " + took + " to receive a reply from the game server" + usual;
    }
    switch (e.place) {
        case NetworkPlace::InsideHome:
            return text + (e.router_ms ? " The reply from the home router was also slow, so the cause is between this PC and the router."
                                       : " The home router did not reply either, so the cause is between this PC and the router.");
        case NetworkPlace::OutsideHome:
            return text + " The home router replied as usual, so the cause is beyond the router (outside the home).";
        case NetworkPlace::Unknown:
            break;
    }
    return text + " It is not known whether the cause is inside or outside the home.";
}

} // namespace

std::string utc_time_text(std::chrono::system_clock::time_point time) {
    const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
    const std::time_t seconds = static_cast<std::time_t>(since / 1000);
    std::tm parts{};
    if (gmtime_s(&parts, &seconds) != 0) return {};
    char text[40]{};
    std::snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                  parts.tm_hour, parts.tm_min, parts.tm_sec, static_cast<int>(since % 1000));
    return text;
}

DiagnosticReport make_network_report(NetworkReportInput input) {
    const NetworkEvent& e = input.event;
    DiagnosticReport report;
    report.timestamp_utc = std::move(input.start_utc);
    report.trigger.trigger_timestamp_qpc = input.start_qpc;
    report.trigger.duration_ms = e.longest_ms();
    report.trigger.glitch_count = e.interruption ? 1u : 0u; // 重さを決める時に使う
    report.trigger.target_pid = input.target_pid;
    report.trigger.source = TriggerSource::NETWORK;
    report.target_process = std::move(input.target_process);
    report.qpc_frequency = input.qpc_frequency;
    report.redacted = input.redact;

    Diagnosis cause;
    cause.hypothesis = e.interruption ? "network_interruption" : "network_delay";
    cause.confidence = 1.0;
    cause.summary = summary_text(e);
    report.diagnoses.push_back(std::move(cause));
    report.attribution = AttributionTag::NETWORK;
    report.network = std::move(input.event);
    return report;
}

nlohmann::json network_event_json(const NetworkEvent& e) {
    nlohmann::json responses = nlohmann::json::array();
    for (const NetworkEvent::Response& r : e.responses) responses.push_back({ rounded(r.offset_ms), rounded(r.response_ms) });
    const auto if_happened = [](bool happened, double ms) { return happened ? nlohmann::json(rounded(ms)) : nlohmann::json(nullptr); };
    return {
        {"kind", e.interruption ? "interruption" : "delay"},
        {"response_ms", if_happened(e.late_reply(), e.response_ms)},
        {"receiving_stopped_ms", if_happened(e.missing_received_data(), e.stopped_ms)},
        {"usual_response_ms", rounded(e.usual_ms)},
        {"recorded_when_slower_than_usual_by_ms", rounded(e.threshold_ms)},
        {"lasted_ms", rounded(e.lasted_ms)},
        {"reply_was_late", e.late_reply()},
        {"received_data_was_missing", e.missing_received_data()},
        {"connection_lost", e.connection_lost},
        {"resent_packets", e.resent_packets},
        {"resend_timeouts", e.resend_timeouts},
        {"place", network_place_to_string(e.place)},
        {"router_usual_response_ms", rounded_or_null(e.router_usual_ms)},
        {"router_slowest_response_ms", rounded_or_null(e.router_ms)},
        {"response_times_offset_ms_and_response_ms", std::move(responses)}
    };
}

nlohmann::json network_summary_json(const NetworkSummary& s) {
    nlohmann::json periods = nlohmann::json::array();
    for (const NetworkSummary::Period& p : s.periods) {
        periods.push_back({
            {"start_utc", p.time_utc},
            {"usual_response_ms", rounded(p.usual_ms)},
            {"slowest_response_ms", rounded(p.max_ms)},
            {"longest_receiving_stopped_ms", rounded_or_null(p.stopped_max_ms)},
            {"resent_packets", p.resent_packets}
        });
    }
    const bool measured = s.status == NetworkStatus::Measured;
    const auto value = [measured](double ms) { return measured ? nlohmann::json(rounded(ms)) : nlohmann::json(nullptr); };
    return {
        {"status", network_status_to_string(s.status)},
        {"usual_response_ms", value(s.usual_ms)},
        {"slowest_response_ms", value(s.max_ms)},
        {"longest_receiving_stopped_ms", measured ? rounded_or_null(s.stopped_max_ms) : nlohmann::json(nullptr)},
        {"responses", s.responses},
        {"resent_packets", s.resent_packets},
        {"recorded_when_slower_than_usual_by_ms", rounded(s.threshold_ms)},
        {"delays_recorded", s.delays},
        {"interruptions_recorded", s.interruptions},
        {"recorded_by_place", {
            {"inside_home", s.inside_home},
            {"outside_home", s.outside_home},
            {"unknown", s.place_unknown}
        }},
        {"router", {
            {"usual_response_ms", rounded_or_null(s.router_usual_ms)},
            {"slowest_response_ms", rounded_or_null(s.router_max_ms)},
            {"replies", s.router_replies},
            {"no_replies", s.router_no_replies}
        }},
        {"every_5_minutes", std::move(periods)},
        {"measurement", {
            {"connections_found", s.connections_found},
            {"connections_measured", s.connections_measured},
            {"reads", s.reads},
            {"late_reads", s.late_reads},
            {"method", s.by_round_trip_samples ? "round_trip_samples" : "acknowledged_data"},
            {"enable_error", s.enable_error},
            {"read_error", s.read_error}
        }}
    };
}

} // namespace stuttometer
