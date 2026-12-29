#pragma once

// メインの画面・記録の概要・通知・保存する画像で、共通に使う文を作る。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 文そのものは lang/*.json にある。ここでは、記録の中身から文を選んで組み立てる。

#include "stuttometer/correlator.hpp"
#include "stuttometer/network_event.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace stuttometer::ui {

// 名前(原因・検出元・検出理由・分類・場面・記録の種類・アプリや部品)
[[nodiscard]] std::wstring cause_name(std::string_view hypothesis);
[[nodiscard]] std::wstring source_name(TriggerSource source);
[[nodiscard]] std::wstring reason_name(TriggerReason reason);
[[nodiscard]] std::wstring attribution_name(AttributionTag tag);
[[nodiscard]] std::wstring scene_name(EventContextClass scene);
[[nodiscard]] std::wstring tier_name(std::string_view tier);
[[nodiscard]] std::wstring part_name(std::string_view english);

// 原因の短い説明(通知に使う。例「割り込み処理(DPC)が 6.32 ms 続きました。」)
[[nodiscard]] std::wstring short_summary(std::string_view hypothesis, std::string_view summary);

// 原因の説明(プログラムが作った英語の文を、選択中の言語にする)
[[nodiscard]] std::wstring full_summary(std::string_view summary);

// 「検出理由」の短い文(例「通常より長いフレーム [読み込み中]」)
[[nodiscard]] std::wstring detected_by(const DiagnosticReport& report);

// 通信の遅延が起きた場所(例「家の外」)と、その説明(例「ルーターより先」)
[[nodiscard]] std::wstring network_place_name(NetworkPlace place);
[[nodiscard]] std::wstring network_place_detail(NetworkPlace place);

// 通信の遅延を測っていない時の、その理由(測っている時は空)
[[nodiscard]] std::wstring network_not_measured(const NetworkSummary& summary);

// 世界標準時の文字(2026-12-28T12:47:53.204Z)を、この PC の時刻の文字にする
enum class TimeStyle { DateTime, TimeOnly };
[[nodiscard]] std::wstring local_time(std::string_view utc_iso8601, TimeStyle style);

// 数字を決まった桁で文字にする(1,234 のような区切りを付ける)
[[nodiscard]] std::wstring grouped(uint64_t value);

// この PC の GPU の会社
enum class GpuVendor : uint8_t { AMD, NVIDIA, Intel };
[[nodiscard]] bool gpu_vendor_from_device_id(std::wstring_view device_id, GpuVendor& out) noexcept;
[[nodiscard]] std::vector<GpuVendor> detect_gpu_vendors();

// 詳細の欄の1行。label がある時は「見出し → 値」の行、無い時は文だけの行。
struct DetailLine {
    std::wstring label;
    std::wstring value;
    std::wstring hang; // 長くて折り返した時に、2行目からの頭に付ける物(label が無い時だけ使う)
};

// 選択したカクつきの詳細
[[nodiscard]] std::vector<DetailLine> report_lines(uint32_t id, const DiagnosticReport& report);

// カクつきを選択していない時の案内
struct GuideInput {
    std::wstring save_dir;              // 記録の保存先(空の時は、自動で保存しない設定)
    std::vector<std::wstring> logs;     // アプリからのメッセージ(プログラムが作った英語の文のまま)
    std::vector<GpuVendor> gpu_vendors; // 空の時は、3社の手順を全部表示する
};
[[nodiscard]] std::vector<DetailLine> guide_lines(const GuideInput& input);

// アプリからのメッセージの1行(プログラムが書き出したままの文字)を、読める文字にする
[[nodiscard]] std::wstring decode_log(std::string_view bytes);

// アプリからのメッセージの1行を、選択中の言語にする
[[nodiscard]] std::wstring log_line(std::wstring_view line);

// 幅を測る関数(戻り値は画面の点の数)
using MeasureText = std::function<int(std::wstring_view)>;

// max_width に収まるように、文を分ける。言葉の途中と、行の頭に置けない記号の前では分けない。
[[nodiscard]] std::vector<std::wstring> wrap_text(std::wstring_view text, int max_width, const MeasureText& measure);

// 詳細の欄に入れる文字にする。値は、タブで tab_px の位置から書き始める。
[[nodiscard]] std::wstring compose_detail(const std::vector<DetailLine>& lines, int width, int tab_px, const MeasureText& measure);

} // namespace stuttometer::ui
