#ifndef MATCHBOX_SIMULATOR_H
#define MATCHBOX_SIMULATOR_H

// =============================================================================
// Agent-based market simulator. Drives an Exchange with semi-realistic order
// flow so the engine can be exercised end-to-end:
//
//   * a market maker continuously re-quotes a two-sided market around a fair
//     value (random-walk),
//   * noise traders send a mix of passive limits and marketable IOC/market
//     orders that cross the spread and move the price.
//
// Fully deterministic for a given seed -> reproducible runs and replay tests.
// =============================================================================

#include "matchbox/exchange.h"

#include <cstdint>
#include <random>

namespace mb {

struct SimConfig {
    SymbolId sym            = 1;
    Price    initial_fair   = 10000;   // in ticks
    double   volatility     = 3.0;     // stddev of per-step fair move (ticks)
    Price    mm_half_spread = 2;       // maker quotes fair +/- this
    Qty      mm_size        = 50;      // size per maker quote
    double   trade_prob     = 0.6;     // P(noise trader acts) per step
    double   aggressive_prob= 0.5;     // P(noise order is marketable)
    Qty      noise_max_qty  = 40;
    Ts       step_dt_ns     = 1'000'000; // 1 ms per step
    int      num_traders    = 8;
    std::uint64_t seed      = 12345;
};

class MarketSimulator {
public:
    MarketSimulator(Exchange& ex, SimConfig cfg)
        : m_ex(ex), m_cfg(cfg), m_rng(cfg.seed), m_fair((double)cfg.initial_fair) {}

    void step();
    void run(int steps) { for (int i = 0; i < steps; ++i) step(); }

    double fair() const { return m_fair; }

private:
    Price clamp_pos(Price p) const { return p < 1 ? 1 : p; }

    Exchange&        m_ex;
    SimConfig        m_cfg;
    std::mt19937_64  m_rng;
    double           m_fair;
    OrderId          m_mm_bid = kNoOrder;
    OrderId          m_mm_ask = kNoOrder;
    AccountId        m_mm = 1;
};

} // namespace mb

#endif // MATCHBOX_SIMULATOR_H
