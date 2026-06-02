// =============================================================================
// MatchBox market simulation. Runs the agent-based simulator against the
// exchange and prints a dashboard: final book, market-data stats, latency
// percentiles, and throughput. Optional args: [steps] [seed].
// =============================================================================

#include "matchbox/exchange.h"
#include "matchbox/simulator.h"
#include "util.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace mb;

int main(int argc, char** argv) {
    int steps = (argc > 1) ? std::atoi(argv[1]) : 50000;
    std::uint64_t seed = (argc > 2) ? std::strtoull(argv[2], nullptr, 10) : 20240601ULL;

    Exchange ex(false); // journaling off for raw throughput
    SymbolConfig cfg; cfg.id = 1; cfg.name = "SIMX"; cfg.policy = MatchPolicy::fifo;
    cfg.candle_interval_ns = 1'000'000'000;
    ex.define_symbol(cfg);

    SimConfig sc; sc.sym = 1; sc.seed = seed; sc.initial_fair = 10000;
    sc.volatility = 4.0; sc.num_traders = 12;
    MarketSimulator sim(ex, sc);

    std::printf("\033[1mMatchBox simulation\033[0m  steps=%d seed=%llu\n",
                steps, (unsigned long long)seed);

    auto t0 = std::chrono::steady_clock::now();
    sim.run(steps);
    ex.end_session();
    auto t1 = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();

    print_rule("Final book (top 6 levels)");
    print_l2(ex.book(1), 6);

    print_rule("Market data");
    const MarketData& md = ex.md(1);
    std::printf("  trades=%llu  volume=%lld  turnover=%lld\n",
        (unsigned long long)md.trade_count(), (long long)md.volume(), (long long)md.turnover());
    std::printf("  vwap=%.2f  high=%lld  low=%lld  last=%lld\n",
        md.vwap(), (long long)md.high(), (long long)md.low(),
        (long long)(md.has_last()?md.last():0));
    std::printf("  candles=%zu (interval=%lldns)\n",
        md.candles().size(), (long long)md.candle_interval());

    print_rule("Order processing latency (in-engine, nanoseconds)");
    const LatencyHistogram& L = ex.latency();
    std::printf("  count=%llu  min=%llu  mean=%.0f\n",
        (unsigned long long)L.count(), (unsigned long long)L.min(), L.mean());
    std::printf("  p50=%llu  p90=%llu  p99=%llu  p999=%llu  max=%llu\n",
        (unsigned long long)L.percentile(50), (unsigned long long)L.percentile(90),
        (unsigned long long)L.percentile(99), (unsigned long long)L.percentile(99.9),
        (unsigned long long)L.max());

    print_rule("Throughput");
    std::printf("  %llu commands in %.3fs  = %.0f orders/sec  (%zu total events)\n",
        (unsigned long long)L.count(), secs,
        L.count() / (secs > 0 ? secs : 1), ex.reports().size());

    return 0;
}
