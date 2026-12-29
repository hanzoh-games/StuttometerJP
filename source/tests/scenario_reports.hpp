#pragma once

// 検査に使う、作り物の記録。test_correlator.cpp の全部の場面を動かして集める。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/correlator.hpp"

#include <vector>

namespace stuttometer::test {

// 場面を動かして、出来た記録を全部返す(1回だけ動かす)。場面の側の検査が落ちた時は、例外を投げる。
const std::vector<DiagnosticReport>& scenario_reports();

} // namespace stuttometer::test
