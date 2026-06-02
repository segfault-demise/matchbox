#ifndef MATCHBOX_MARKET_DATA_H
#define MATCHBOX_MARKET_DATA_H

// =============================================================================
// Market-data aggregation per symbol: trade tape statistics, session VWAP, and
// OHLCV candle construction. Fed the public TradePrint stream produced by the
// matching engine.
// =============================================================================

#include "matchbox/types.h"

#include <vector>

namespace mb {

struct Candle {
    Ts       start    = 0;   // bucket start (logical ns)
    Price    open     = 0;
    Price    high     = 0;
    Price    low      = 0;
    Price    close    = 0;
    Qty      volume   = 0;
    Notional turnover = 0;   // sum(px*qty)
    bool     valid    = false;
};

class MarketData {
public:
    explicit MarketData(Ts candle_interval_ns = 1'000'000'000 /* 1s */)
        : m_interval(candle_interval_ns) {}

    void on_trade(const TradePrint& t) {
        ++m_trade_count;
        m_volume   += t.qty;
        m_turnover += (Notional)t.price * t.qty;
        m_last      = t.price;
        m_has_last  = true;
        if (!m_has_hl) { m_high = m_low = t.price; m_has_hl = true; }
        else { if (t.price > m_high) m_high = t.price; if (t.price < m_low) m_low = t.price; }
        roll_candle(t.ts);
        Candle& c = m_candles.back();
        if (!c.valid) { c.open = c.high = c.low = t.price; c.valid = true; }
        c.high = std::max(c.high, t.price);
        c.low  = std::min(c.low, t.price);
        c.close = t.price;
        c.volume += t.qty;
        c.turnover += (Notional)t.price * t.qty;
    }

    // session aggregates
    std::uint64_t trade_count() const { return m_trade_count; }
    Qty      volume()   const { return m_volume; }
    Notional turnover() const { return m_turnover; }
    bool     has_last() const { return m_has_last; }
    Price    last()     const { return m_last; }
    bool     has_hl()   const { return m_has_hl; }
    Price    high()     const { return m_high; }
    Price    low()      const { return m_low; }
    // volume-weighted average price for the session
    double   vwap() const { return m_volume ? (double)m_turnover / (double)m_volume : 0.0; }

    const std::vector<Candle>& candles() const { return m_candles; }
    Ts candle_interval() const { return m_interval; }

    void reset() {
        m_trade_count = 0; m_volume = 0; m_turnover = 0;
        m_has_last = m_has_hl = false; m_last = m_high = m_low = 0;
        m_candles.clear();
    }

private:
    void roll_candle(Ts ts) {
        Ts bucket = (ts / m_interval) * m_interval;
        if (m_candles.empty() || m_candles.back().start != bucket) {
            Candle c; c.start = bucket; m_candles.push_back(c);
        }
    }

    Ts m_interval;
    std::vector<Candle> m_candles;
    std::uint64_t m_trade_count = 0;
    Qty m_volume = 0;
    Notional m_turnover = 0;
    Price m_last = 0, m_high = 0, m_low = 0;
    bool m_has_last = false, m_has_hl = false;
};

} // namespace mb

#endif // MATCHBOX_MARKET_DATA_H
