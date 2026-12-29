// 作り物の記録を集める部分。説明は scenario_reports.hpp を参照。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "scenario_reports.hpp"
#include "network_samples.hpp"

namespace stuttometer {
static std::vector<DiagnosticReport>& collected_reports() {
    static std::vector<DiagnosticReport> v;
    return v;
}
class CollectingEngine : public CorrelationEngine {
public:
    // 画面のプログラムは、ファイルの場所を調べる物(3つ目)を渡さない。渡した場面の記録は、画面には出ないので集めない
    explicit CollectingEngine(const DriverSymbolResolver& drivers, const CorrelatorThresholds& thresholds = CorrelatorThresholds{},
                              const AntimalwarePathResolver* path_resolver = nullptr)
        : CorrelationEngine(drivers, thresholds, path_resolver), collects_(path_resolver == nullptr) {}
    DiagnosticReport correlate(const std::vector<EtwEventRecord>& snapshot, const TriggerInfo& trigger, uint64_t qpc_freq,
                               const CorrelateOptions& options, const ProviderContext& ctx = ProviderContext{},
                               uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) const {
        return keep(CorrelationEngine::correlate(snapshot, trigger, qpc_freq, options, ctx, a, b, c, d));
    }
    DiagnosticReport correlate(const std::vector<EtwEventRecord>& snapshot, const TriggerInfo& trigger, uint64_t qpc_freq,
                               const ProviderContext& ctx = ProviderContext{},
                               uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) const {
        return keep(CorrelationEngine::correlate(snapshot, trigger, qpc_freq, ctx, a, b, c, d));
    }
private:
    DiagnosticReport keep(DiagnosticReport r) const {
        if (collects_) collected_reports().push_back(r);
        return r;
    }
    bool collects_;
};
} // namespace stuttometer

#define CorrelationEngine CollectingEngine
#define main correlator_scenarios_main
#include "test_correlator.cpp"
#undef main
#undef CorrelationEngine

namespace stuttometer::test {

const std::vector<DiagnosticReport>& scenario_reports() {
    static const bool ran = [] {
        std::ostringstream quiet; // 場面の側の表示は出さない
        auto* old = std::cout.rdbuf(quiet.rdbuf());
        const int rc = correlator_scenarios_main();
        std::cout.rdbuf(old);
        STUTTO_ASSERT(rc == 0);
        for (auto& r : network_reports()) collected_reports().push_back(std::move(r)); // 通信の遅延と中断
        return true;
    }();
    (void)ran;
    return collected_reports();
}

} // namespace stuttometer::test
