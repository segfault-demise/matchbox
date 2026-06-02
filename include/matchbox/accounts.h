#ifndef MATCHBOX_ACCOUNTS_H
#define MATCHBOX_ACCOUNTS_H

// =============================================================================
// Position and P&L tracking per (account, symbol).
//
// Uses signed positions and average-cost accounting:
//   * trading in the direction of the position increases size and re-averages
//   * trading against the position realizes P&L on the closed quantity
//   * a flip (close past zero) realizes on the closed part and re-opens the
//     remainder at the trade price
// =============================================================================

#include "matchbox/types.h"

#include <unordered_map>
#include <vector>

namespace mb {

struct Position {
    Qty      qty       = 0;   // signed: + long, - short
    double   avg_px    = 0.0; // average entry price of the open position
    Notional realized  = 0;   // realized P&L in price*qty units
    Qty      bought    = 0;   // lifetime
    Qty      sold      = 0;

    double unrealized(Price mark) const {
        return (double)qty * ((double)mark - avg_px);
    }
};

class Accounts {
public:
    // Apply one fill. side is the side of THIS account's order.
    void on_fill(AccountId acct, SymbolId sym, Side side, Price px, Qty qty) {
        Position& p = m_pos[key(acct, sym)];
        const Qty signed_qty = (side == Side::buy) ? qty : -qty;
        if (side == Side::buy) p.bought += qty; else p.sold += qty;

        if (p.qty == 0 || (p.qty > 0) == (signed_qty > 0)) {
            // opening or adding in same direction: re-average
            double new_abs = (double)std::llabs(p.qty) + qty;
            p.avg_px = (p.avg_px * std::llabs(p.qty) + (double)px * qty) / new_abs;
            p.qty += signed_qty;
        } else {
            // reducing / closing / flipping
            Qty closing = std::min<Qty>(std::llabs(signed_qty), std::llabs(p.qty));
            // realized: for a long being sold, (px - avg)*closing; for short, (avg - px)*closing
            double pnl = (p.qty > 0) ? ((double)px - p.avg_px) * closing
                                     : (p.avg_px - (double)px) * closing;
            p.realized += (Notional)pnl;
            p.qty += signed_qty;
            if ((p.qty > 0) != (p.qty - signed_qty > 0) && p.qty != 0) {
                // flipped through zero: remainder opens at trade price
                p.avg_px = (double)px;
            } else if (p.qty == 0) {
                p.avg_px = 0.0;
            }
        }
    }

    const Position* get(AccountId acct, SymbolId sym) const {
        auto it = m_pos.find(key(acct, sym));
        return it == m_pos.end() ? nullptr : &it->second;
    }

    double total_realized(AccountId acct) const {
        double r = 0;
        for (auto& [k, p] : m_pos) if ((std::uint32_t)(k >> 32) == acct) r += (double)p.realized;
        return r;
    }

    void reset() { m_pos.clear(); }

private:
    static std::uint64_t key(AccountId a, SymbolId s) {
        return ((std::uint64_t)a << 32) | s;
    }
    std::unordered_map<std::uint64_t, Position> m_pos;
};

} // namespace mb

#endif // MATCHBOX_ACCOUNTS_H
