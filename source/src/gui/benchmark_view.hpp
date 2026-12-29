#pragma once

#include <windows.h>
#include <memory>
#include <functional>
#include <string>
#include "stuttometer/session_benchmark.hpp"

namespace stuttometer::gui {

void ShowBenchmarkView(
    HWND parent_hwnd,
    std::shared_ptr<SessionBenchmark> benchmark,
    std::function<bool()> is_capturing_fn = nullptr,
    // 日本語版で足した物: 「概要をコピー」で、概要の後ろに付ける文(PC とゲームの設定の情報)
    std::function<std::wstring()> extra_text_fn = nullptr
);

} // namespace stuttometer::gui
