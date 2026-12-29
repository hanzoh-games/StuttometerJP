// 画面に表示する文を組み立てる。説明は ui_text.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/ui_text.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/privilege_utils.hpp"

#include <windows.h>
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>

#include <algorithm>
#include <array>
#include <cwchar>

namespace stuttometer::ui {

namespace {

using i18n::Arg;

[[nodiscard]] std::wstring keyed(std::string_view group, std::string_view name) {
    std::string key(group);
    key.append(name);
    return tr(key);
}

[[nodiscard]] std::wstring join(const std::vector<std::wstring>& parts, const wchar_t* separator) {
    std::wstring out;
    for (const auto& p : parts) {
        if (p.empty()) continue;
        if (!out.empty()) out.append(separator);
        out.append(p);
    }
    return out;
}

[[nodiscard]] std::wstring percent(double ratio, int decimals) {
    return i18n::number(ratio * 100.0, decimals);
}

constexpr const wchar_t* COLUMN_GAP = L"  |  ";

} // namespace

std::wstring cause_name(std::string_view hypothesis) {
    static constexpr std::array<std::string_view, 19> known = {
        "dpc_isr_spike", "disk_io_stall", "context_switch_interference", "gpu_pipeline_stall",
        "dwm_compositor_stall", "page_fault_stall", "thermal_throttle", "antimalware_interference",
        "d3d12_shader_pso_compilation_stall", "vram_exhaustion_paging_stall", "virtual_memory_allocation_stall",
        "low_memory_working_set_trim_stall", "physical_memory_allocation_latency", "frame_pacing_judder",
        "unprofiled_hardware_or_smi_stall", "insufficient_evidence", "unattributed",
        "network_delay", "network_interruption"
    };
    if (hypothesis.empty() || hypothesis == "none" || hypothesis == "None") return tr("cause.none");
    if (hypothesis == "Other") return tr("cause.other");
    if (std::find(known.begin(), known.end(), hypothesis) != known.end()) return keyed("cause.", hypothesis);
    return utf8_to_utf16(hypothesis);
}

std::wstring source_name(TriggerSource source) { return keyed("source.", trigger_source_to_string(source)); }
std::wstring reason_name(TriggerReason reason) { return keyed("reason.", trigger_reason_to_string(reason)); }
std::wstring attribution_name(AttributionTag tag) { return keyed("attribution.", attribution_to_string(tag)); }
std::wstring scene_name(EventContextClass scene) { return keyed("scene.", event_context_class_to_string(scene)); }

std::wstring tier_name(std::string_view tier) {
    if (is_minimal_provider_tier(tier)) return tr("tier.minimal");
    if (is_standard_provider_tier(tier)) return tr("tier.standard");
    if (is_full_provider_tier(tier)) return tr("tier.full");
    return utf8_to_utf16(tier);
}

std::wstring part_name(std::string_view english) { return i18n::generated("name.", english); }

std::wstring short_summary(std::string_view hypothesis, std::string_view summary) {
    if (i18n::generated_matches("short.", summary)) return i18n::generated("short.", summary);
    return hypothesis.empty() ? full_summary(summary) : cause_name(hypothesis);
}

std::wstring full_summary(std::string_view summary) { return i18n::generated("diag.", summary); }

std::wstring detected_by(const DiagnosticReport& report) {
    const std::wstring reason = (report.trigger.reason != TriggerReason::NONE)
        ? reason_name(report.trigger.reason)
        : source_name(report.trigger.source);
    switch (report.event_context.classification) {
        case EventContextClass::LOADING_SCREEN:   return trf("list.reason_loading", { { "reason", reason } });
        case EventContextClass::STATE_TRANSITION: return trf("list.reason_transition", { { "reason", reason } });
        default:                                  return reason;
    }
}

std::wstring network_place_name(NetworkPlace place) { return keyed("network.place_", network_place_to_string(place)); }
std::wstring network_place_detail(NetworkPlace place) { return keyed("network.where_", network_place_to_string(place)); }

std::wstring network_not_measured(const NetworkSummary& summary) {
    switch (summary.status) {
        case NetworkStatus::Measured:     return {};
        case NetworkStatus::AllApps:      return tr("network.not_measured_all_apps");
        case NetworkStatus::GameNotFound: return tr("network.not_measured_no_game");
        case NetworkStatus::NoConnection: return tr("network.not_measured_no_connection");
        case NetworkStatus::Failed:
            return trf("network.not_measured_failed", { { "code", summary.enable_error ? summary.enable_error : summary.read_error } });
        case NetworkStatus::Off:          break;
    }
    return tr("network.not_measured_off");
}

std::wstring local_time(std::string_view utc_iso8601, TimeStyle style) {
    const std::wstring raw = utf8_to_utf16(utc_iso8601);
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
    const int n = swscanf_s(raw.c_str(), L"%4u-%2u-%2uT%2u:%2u:%2u.%3u", &y, &mo, &d, &h, &mi, &s, &ms);
    if (n < 6) return raw;
    SYSTEMTIME utc{};
    utc.wYear = static_cast<WORD>(y);
    utc.wMonth = static_cast<WORD>(mo);
    utc.wDay = static_cast<WORD>(d);
    utc.wHour = static_cast<WORD>(h);
    utc.wMinute = static_cast<WORD>(mi);
    utc.wSecond = static_cast<WORD>(s);
    utc.wMilliseconds = static_cast<WORD>(n >= 7 ? ms : 0);
    SYSTEMTIME local{};
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return raw;
    wchar_t buf[40]{};
    if (style == TimeStyle::TimeOnly) {
        swprintf_s(buf, L"%02u:%02u:%02u.%03u", local.wHour, local.wMinute, local.wSecond, local.wMilliseconds);
    } else {
        swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u.%03u", local.wYear, local.wMonth, local.wDay,
                   local.wHour, local.wMinute, local.wSecond, local.wMilliseconds);
    }
    return buf;
}

std::wstring grouped(uint64_t value) {
    std::wstring digits = std::to_wstring(value);
    for (std::size_t pos = digits.size(); pos > 3; ) {
        pos -= 3;
        digits.insert(pos, 1, L',');
    }
    return digits;
}

bool gpu_vendor_from_device_id(std::wstring_view device_id, GpuVendor& out) noexcept {
    const std::size_t pos = device_id.find(L"VEN_");
    if (pos == std::wstring_view::npos || device_id.size() < pos + 8) return false;
    const std::wstring_view code = device_id.substr(pos + 4, 4);
    if (code == L"1002") { out = GpuVendor::AMD; return true; }
    if (code == L"10DE" || code == L"10de") { out = GpuVendor::NVIDIA; return true; }
    if (code == L"8086") { out = GpuVendor::Intel; return true; }
    return false;
}

std::vector<GpuVendor> detect_gpu_vendors() {
    std::vector<GpuVendor> found;
    const HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return found;
    SP_DEVINFO_DATA info{};
    info.cbSize = sizeof(info);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &info); ++i) {
        wchar_t id[256]{};
        GpuVendor vendor{};
        if (SetupDiGetDeviceInstanceIdW(devices, &info, id, static_cast<DWORD>(std::size(id)), nullptr) &&
            gpu_vendor_from_device_id(id, vendor) &&
            std::find(found.begin(), found.end(), vendor) == found.end()) {
            found.push_back(vendor);
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    std::sort(found.begin(), found.end());
    return found;
}

// 通信の遅延・中断の詳細。フレームと、カクつきの調べ方の項目は無い
static std::vector<DetailLine> network_lines(uint32_t id, const DiagnosticReport& r) {
    const NetworkEvent& e = *r.network;
    std::vector<DetailLine> out;
    const auto item = [&](std::string_view label_key, std::wstring value) { out.push_back({ tr(label_key), std::move(value), {} }); };
    const auto ms = [](double value) { return trf("detail.network_ms", { { "ms", value, 1 } }); };

    out.push_back({ {}, trf("detail.network_title", { { "id", id }, { "time", local_time(r.timestamp_utc, TimeStyle::DateTime) } }), {} });
    out.push_back({});
    item("detail.target", trf("detail.network_target", {
        { "name", r.target_process.empty() ? std::wstring(tr("name.target")) : utf8_to_utf16(r.target_process) },
        { "pid", r.trigger.target_pid } }));
    item("detail.trigger", source_name(r.trigger.source));
    // 返事の遅れと、受け取るデータの欠けは、別の名前で表示する。長かった方を先にする
    const std::wstring response = e.late_reply() ? trf("detail.network_with_usual", { { "ms", e.response_ms, 1 }, { "usual", e.usual_ms, 1 } })
                                                 : trf("detail.network_usual_only", { { "usual", e.usual_ms, 1 } });
    if (!e.mainly_stopped()) item("detail.network_response", response);
    if (e.missing_received_data()) item("detail.network_missing", ms(e.stopped_ms));
    if (e.mainly_stopped()) item("detail.network_response", response);
    item("detail.network_lasted", ms(e.lasted_ms));
    item("detail.network_resent", trf("detail.network_resent_value", { { "count", e.resent_packets }, { "timeouts", e.resend_timeouts } }));
    item("detail.network_place", trf("detail.network_place_value", { { "place", network_place_name(e.place) }, { "detail", network_place_detail(e.place) } }));
    if (!e.router_usual_ms) {
        item("detail.network_router", tr("detail.network_router_none"));
    } else if (!e.router_ms) {
        item("detail.network_router", trf("detail.network_router_no_reply", { { "usual", *e.router_usual_ms, 1 } }));
    } else {
        item("detail.network_router", trf("detail.network_with_usual", { { "ms", *e.router_ms, 1 }, { "usual", *e.router_usual_ms, 1 } }));
    }
    out.push_back({});
    for (const auto& diag : r.diagnoses) {
        item("detail.network_cause", cause_name(diag.hypothesis));
        item("detail.summary", full_summary(diag.summary));
    }
    return out;
}

std::vector<DetailLine> report_lines(uint32_t id, const DiagnosticReport& r) {
    if (r.network) return network_lines(id, r); // 日本語版で足した物
    std::vector<DetailLine> out;
    auto text = [&](std::wstring value, std::wstring hang = {}) {
        out.push_back({ {}, std::move(value), std::move(hang) });
    };
    auto item = [&](std::string_view label_key, std::wstring value) {
        out.push_back({ tr(label_key), std::move(value), {} });
    };
    auto blank = [&] { out.push_back({}); };

    text(trf("detail.title", { { "id", id }, { "time", local_time(r.timestamp_utc, TimeStyle::DateTime) } }));
    blank();

    if (r.target_process.empty() && r.trigger.target_pid == 0) {
        item("detail.target", tr("detail.target_all"));
    } else {
        item("detail.target", trf("detail.target_value", {
            { "name", r.target_process.empty() ? std::wstring(tr("name.target")) : utf8_to_utf16(r.target_process) },
            { "pid", r.trigger.target_pid },
            { "tid", r.trigger.target_tid } }));
    }
    if (r.trigger.source == TriggerSource::AUDIO_GLITCH && r.trigger.audio_origin_pid != 0) {
        item("detail.audio_origin", trf("detail.audio_origin_value", { { "pid", r.trigger.audio_origin_pid } }));
    }

    const std::wstring group = attribution_name(r.attribution);
    if (r.attribution_process.empty()) {
        item("detail.attribution", group);
    } else {
        const std::wstring name = part_name(r.attribution_process);
        const std::wstring pid = std::to_wstring(r.attribution_pid);
        // PID 4 は Windows 自身で、いつも同じ番号なので表示しない。名前が番号だけの時も、同じ番号を2回表示しない
        const bool show_pid = r.attribution_pid != 0 && r.attribution_pid != 4 && name.find(pid) == std::wstring::npos;
        if (show_pid) {
            item("detail.attribution", trf("detail.attribution_pid", { { "group", group }, { "name", name }, { "pid", pid } }));
        } else if (name.find(L'(') != std::wstring::npos) {
            // 名前にかっこがある時は、かっこを重ねない
            item("detail.attribution", trf("detail.attribution_long", { { "group", group }, { "name", name } }));
        } else {
            item("detail.attribution", trf("detail.attribution_value", { { "group", group }, { "name", name } }));
        }
    }
    if (!r.frame_timeline.empty()) item("detail.frames", std::to_wstring(r.frame_timeline.size()));

    item("detail.trigger", r.trigger.reason == TriggerReason::NONE
        ? source_name(r.trigger.source)
        : trf("detail.trigger_value", { { "source", source_name(r.trigger.source) }, { "reason", reason_name(r.trigger.reason) } }));
    if (r.trigger.baseline_avg_ms > 0.0) {
        item("detail.baseline", trf("detail.baseline_value", {
            { "fps", r.trigger.baseline_fps, 1 }, { "ms", r.trigger.baseline_avg_ms, 1 }, { "ratio", r.trigger.spike_ratio, 1 } }));
    }

    if (r.trigger.source == TriggerSource::FRAME_PACING_JUDDER || r.trigger.reason == TriggerReason::CADENCE_JUDDER) {
        if (r.trigger.judder_alternations > 0 && r.trigger.judder_max_swing_q100 > 0) {
            item("detail.judder", trf("detail.judder_swing", {
                { "ms", r.trigger.duration_ms, 2 }, { "count", static_cast<uint32_t>(r.trigger.judder_alternations) },
                { "swing", static_cast<uint32_t>(r.trigger.judder_max_swing_q100) } }));
        } else if (r.trigger.judder_alternations > 0) {
            item("detail.judder", trf("detail.judder_count", {
                { "ms", r.trigger.duration_ms, 2 }, { "count", static_cast<uint32_t>(r.trigger.judder_alternations) } }));
        } else {
            item("detail.judder", trf("detail.judder_value", { { "ms", r.trigger.duration_ms, 2 } }));
        }
    } else if (r.trigger.source == TriggerSource::AUDIO_GLITCH) {
        item("detail.audio", trf("detail.audio_value", { { "count", std::max<uint32_t>(1, r.trigger.glitch_count) } }));
    } else {
        const double limit = r.present_threshold_ms + std::max(0.5, r.present_threshold_ms * 0.05);
        item("detail.duration", trf("detail.duration_value", {
            { "ms", r.trigger.duration_ms, 2 }, { "nominal", r.present_threshold_ms, 2 }, { "limit", limit, 2 } }));
    }
    item("detail.window", trf("detail.window_value", { { "pre", r.window_pre_ms, 2 }, { "post", r.window_post_ms, 2 } }));

    std::wstring tier = tier_name(r.provider_tier);
    if (is_kernel_etw_degraded(r)) tier = trf("detail.tier_degraded", { { "tier", tier } });
    item("detail.tier", tier);

    std::wstring scene = scene_name(r.event_context.classification);
    if (r.event_context.classification != EventContextClass::UNCLASSIFIED) {
        std::vector<std::wstring> notes;
        notes.push_back(trf("detail.scene_percent", { { "percent", static_cast<int>(r.event_context.confidence * 100.0 + 0.5) } }));
        if (r.event_context.present_mode_changed) notes.push_back(tr("detail.scene_mode"));
        if (should_suppress_event_context(r.event_context)) notes.push_back(tr("detail.scene_suppressed"));
        scene = trf("detail.scene_value", { { "scene", scene }, { "notes", join(notes, tr("detail.join")) } });
    }
    item("detail.scene", scene);
    blank();

    if (r.diagnoses.empty()) {
        text(tr("detail.no_cause"));
        blank();
    } else {
        text(tr("detail.causes"));
        for (const auto& diag : r.diagnoses) {
            text(trf("detail.cause_rank", {
                { "rank", diag.rank }, { "name", cause_name(diag.hypothesis) }, { "percent", percent(diag.confidence, 1) } }));
            item("detail.summary", full_summary(diag.summary));
            blank();
            if (diag.evidence.empty()) continue;

            text(trf("detail.evidence", { { "count", diag.evidence.size() } }));
            for (std::size_t i = 0; i < diag.evidence.size(); ++i) {
                const auto& ev = diag.evidence[i];
                std::vector<std::wstring> parts;
                parts.push_back(L"    [" + std::to_wstring(i + 1) + L"] " + i18n::generated("evidence.", ev.event_type));
                if (!ev.driver_module.empty()) parts.push_back(part_name(ev.driver_module));
                if (ev.duration_us > 0) parts.push_back(trf("detail.evidence_duration", { { "ms", ev.duration_us / 1000.0, 2 } }));
                parts.push_back(trf("detail.evidence_core", { { "core", static_cast<int>(ev.cpu_core) } }));
                std::wstring offset = i18n::number(ev.offset_from_trigger_ms, 2);
                if (ev.offset_from_trigger_ms >= 0.0 && offset.front() != L'-') offset.insert(0, 1, L'+');
                parts.push_back(trf("detail.evidence_offset", { { "ms", offset } }));
                if (!ev.extra_info.empty()) parts.push_back(i18n::generated("detail_text.", ev.extra_info));
                text(join(parts, COLUMN_GAP), L"          ");
            }
            blank();
        }
    }

    const std::wstring inactive = tr("detail.records_inactive");
    auto count_or_off = [&](bool active, uint64_t count) { return active ? grouped(count) : inactive; };
    text(tr("detail.records"));
    item("detail.records_total", trf("detail.records_total_value", { { "count", grouped(r.total_events) } }));
    item("detail.records_kinds", trf("detail.records_kinds_value", {
        { "dpc", count_or_off(r.provider_context.kernel_dpc_active, r.event_counts.dpc) },
        { "isr", count_or_off(r.provider_context.kernel_dpc_active, r.event_counts.isr) },
        { "disk", count_or_off(r.provider_context.kernel_disk_active, r.event_counts.disk) },
        { "cswitch", count_or_off(r.provider_context.kernel_cswitch_active, r.event_counts.cswitch) },
        { "dxgi", grouped(r.event_counts.dxgi) },
        { "audio", grouped(r.event_counts.audio) } }));
    item("detail.records_lost", trf("detail.records_lost_value", {
        { "drops", grouped(r.dropped_events) }, { "lost", grouped(r.etw_events_lost) },
        { "evictions", grouped(r.unpaired_evictions) }, { "failures", grouped(r.insertion_failures) } }));
    return out;
}

std::wstring decode_log(std::string_view bytes) {
    if (bytes.empty()) return {};
    const int len = static_cast<int>(bytes.size());
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), len, nullptr, 0) > 0) return utf8_to_utf16(bytes);
    // Windows が作った文(ファイルを開けない理由など)は、この PC の文字コードで混ざる事がある
    const int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), len, nullptr, 0);
    if (n <= 0) return utf8_to_utf16(bytes);
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), len, wide.data(), n);
    return wide;
}

std::wstring log_line(std::wstring_view line) {
    return i18n::generated("log.", utf16_to_utf8(line));
}

std::vector<DetailLine> guide_lines(const GuideInput& input) {
    std::vector<DetailLine> out;
    auto text = [&](std::string_view key) { out.push_back({ {}, tr(key), {} }); };
    auto item = [&](std::string_view label_key, std::wstring value) { out.push_back({ tr(label_key), std::move(value), {} }); };
    auto blank = [&] { out.push_back({}); };

    blank();
    text("detail.none_title");
    blank();
    text("detail.none_text");
    blank();
    item("detail.save_to", input.save_dir.empty() ? std::wstring(tr("detail.save_off")) : input.save_dir);
    blank();

    if (!input.logs.empty()) {
        text("detail.logs");
        for (const auto& line : input.logs) out.push_back({ {}, L"    " + log_line(line), L"        " });
        blank();
    }

    text("guide.title");
    for (const char* key : { "guide.step1", "guide.step2", "guide.step3", "guide.step4" }) {
        out.push_back({ {}, tr(key), L"    " });
    }
    blank();

    // フレーム生成を有効にしたまま使う時の設定
    text("guide.fg_title");
    text("guide.fg_why");
    item("guide.fg_keep", tr("guide.fg_keep_steps"));
    text("guide.fg_keep_note");
    blank();

    text("guide.fg_off_title");
    text("guide.fg_off_why");
    item("guide.fg_game", tr("guide.fg_game_steps"));
    auto has = [&](GpuVendor v) {
        return input.gpu_vendors.empty() ||
               std::find(input.gpu_vendors.begin(), input.gpu_vendors.end(), v) != input.gpu_vendors.end();
    };
    if (has(GpuVendor::NVIDIA)) item("guide.fg_nvidia", tr("guide.fg_nvidia_steps"));
    if (has(GpuVendor::AMD)) item("guide.fg_amd", tr("guide.fg_amd_steps"));
    if (has(GpuVendor::Intel)) item("guide.fg_intel", tr("guide.fg_intel_steps"));
    return out;
}

namespace {

[[nodiscard]] bool is_wide_char(wchar_t c) noexcept {
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF);
}

// 行の頭に置かない記号・行の終わりに置かない記号
[[nodiscard]] bool forbidden_at_line_start(wchar_t c) noexcept {
    return std::wstring_view(L"、。,.，．・:;：；?!？！)]}）］｝」』】〉》ーぁぃぅぇぉっゃゅょァィゥェォッャュョ%％…").find(c) != std::wstring_view::npos;
}
[[nodiscard]] bool forbidden_at_line_end(wchar_t c) noexcept {
    return std::wstring_view(L"([{（［｛「『【〈《").find(c) != std::wstring_view::npos;
}

[[nodiscard]] bool can_break_between(wchar_t a, wchar_t b) noexcept {
    if (a >= 0xD800 && a <= 0xDBFF) return false; // 2つで1文字になる組の途中
    if (forbidden_at_line_start(b) || forbidden_at_line_end(a)) return false;
    if (a == L' ') return b != L' ';
    if (b == L' ') return false;
    return is_wide_char(a) || is_wide_char(b) || a == L'→' || b == L'→';
}

} // namespace

std::vector<std::wstring> wrap_text(std::wstring_view text, int max_width, const MeasureText& measure) {
    std::vector<std::wstring> lines;
    std::size_t start = 0;
    while (true) {
        const std::size_t newline = text.find(L'\n', start);
        std::wstring_view rest = text.substr(start, newline == std::wstring_view::npos ? newline : newline - start);
        if (!rest.empty() && rest.back() == L'\r') rest.remove_suffix(1);
        while (measure(rest) > max_width && rest.size() > 1) {
            // 収まる一番長い所を、半分ずつ狭めて探す
            std::size_t lo = 1, hi = rest.size();
            while (lo < hi) {
                const std::size_t mid = (lo + hi + 1) / 2;
                if (measure(rest.substr(0, mid)) <= max_width) lo = mid;
                else hi = mid - 1;
            }
            std::size_t cut = lo;
            while (cut > 0 && !can_break_between(rest[cut - 1], rest[cut])) --cut;
            // 分けられる所が無い時(長いファイルの場所など)は、収まる所で分ける
            const std::size_t first_char = rest.find_first_not_of(L' ');
            if (cut == 0 || first_char == std::wstring_view::npos || cut <= first_char) {
                cut = lo;
                if (cut < rest.size() && rest[cut] >= 0xDC00 && rest[cut] <= 0xDFFF && cut > 1) --cut;
            }
            std::wstring_view head = rest.substr(0, cut);
            while (!head.empty() && head.back() == L' ') head.remove_suffix(1);
            lines.emplace_back(head);
            rest.remove_prefix(cut);
        }
        lines.emplace_back(rest);
        if (newline == std::wstring_view::npos) break;
        start = newline + 1;
    }
    return lines;
}

std::wstring compose_detail(const std::vector<DetailLine>& lines, int width, int tab_px, const MeasureText& measure) {
    std::wstring out;
    for (const auto& line : lines) {
        if (!line.label.empty()) {
            const auto parts = wrap_text(line.value, std::max(40, width - tab_px), measure);
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i == 0) out.append(line.label);
                out.append(L"\t").append(parts[i]).append(L"\r\n");
            }
            continue;
        }
        auto parts = wrap_text(line.value, width, measure);
        if (parts.size() > 1 && !line.hang.empty()) {
            // 2行目からは頭を下げるので、その分だけ狭い幅で分け直す
            const std::wstring rest = line.value.substr(std::min(line.value.size(), line.value.find(parts[0]) + parts[0].size()));
            const std::size_t first = rest.find_first_not_of(L' ');
            std::vector<std::wstring> again{ parts[0] };
            if (first != std::wstring::npos) {
                for (auto& p : wrap_text(std::wstring_view(rest).substr(first), std::max(40, width - measure(line.hang)), measure)) {
                    again.push_back(line.hang + p);
                }
            }
            parts = std::move(again);
        }
        for (const auto& p : parts) out.append(p).append(L"\r\n");
    }
    return out;
}

} // namespace stuttometer::ui
