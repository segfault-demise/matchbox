#include "matchbox/simulator.h"

#include <cmath>

namespace mb {

void MarketSimulator::step() {
    m_ex.advance_time(m_cfg.step_dt_ns);

    // random-walk the fair value
    std::normal_distribution<double> walk(0.0, m_cfg.volatility);
    m_fair += walk(m_rng);
    if (m_fair < 10.0) m_fair = 10.0;

    // market maker re-quotes
    if (m_mm_bid) m_ex.cancel(m_cfg.sym, m_mm, m_mm_bid);
    if (m_mm_ask) m_ex.cancel(m_cfg.sym, m_mm, m_mm_ask);

    Price fp     = (Price)std::llround(m_fair);
    Price bid_px = clamp_pos(fp - m_cfg.mm_half_spread);
    Price ask_px = clamp_pos(fp + m_cfg.mm_half_spread);
    if (ask_px <= bid_px) ask_px = bid_px + 1;

    m_mm_bid = m_ex.submit(m_cfg.sym, m_mm, Side::buy,  OrdType::limit, TIF::gtc, bid_px, m_cfg.mm_size);
    m_mm_ask = m_ex.submit(m_cfg.sym, m_mm, Side::sell, OrdType::limit, TIF::gtc, ask_px, m_cfg.mm_size);

    // a noise trader may act
    std::uniform_real_distribution<double> u(0.0, 1.0);
    if (u(m_rng) < m_cfg.trade_prob) {
        std::uniform_int_distribution<int>  trader_d(2, 2 + m_cfg.num_traders - 1);
        std::uniform_int_distribution<Qty>  qty_d(1, m_cfg.noise_max_qty);
        AccountId acct = (AccountId)trader_d(m_rng);
        Side side = (u(m_rng) < 0.5) ? Side::buy : Side::sell;
        Qty qty = qty_d(m_rng);

        if (u(m_rng) < m_cfg.aggressive_prob) {
            // marketable IOC that crosses the spread
            Price aggressive_px = (side == Side::buy) ? (ask_px + 5) : clamp_pos(bid_px - 5);
            m_ex.submit(m_cfg.sym, acct, side, OrdType::limit, TIF::ioc, aggressive_px, qty);
        } else {
            // passive limit just inside/behind the quote
            std::uniform_int_distribution<int> off(0, 4);
            Price px = (side == Side::buy) ? clamp_pos(bid_px - off(m_rng))
                                           : (ask_px + off(m_rng));
            m_ex.submit(m_cfg.sym, acct, side, OrdType::limit, TIF::day, px, qty);
        }
    }
}

} // namespace mb
