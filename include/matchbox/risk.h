#ifndef MATCHBOX_RISK_H
#define MATCHBOX_RISK_H

// =============================================================================
// Pre-trade risk checks. Run before an order reaches the matching engine.
// Models the kind of fat-finger / position / price-band controls a real
// exchange or broker applies at the gateway.
// =============================================================================

#include "matchbox/types.h"
#include <cstdlib>
#include <unordered_map>

namespace mb {

struct RiskLimits {
    Qty      max_order_qty   = 0;     // 0 = unlimited
    Notional max_order_notional = 0;  // 0 = unlimited (px*qty)
    Qty      max_position    = 0;     // 0 = unlimited (abs)
    int      price_band_bps  = 0;     // 0 = no band; collar around reference px
};

enum class RiskResult { ok, qty, notional, position, price_band, bad_price };

inline const char* to_string(RiskResult r) {
    switch (r) {
        case RiskResult::ok:         return "OK";
        case RiskResult::qty:        return "MAX_ORDER_QTY";
        case RiskResult::notional:   return "MAX_ORDER_NOTIONAL";
        case RiskResult::position:   return "MAX_POSITION";
        case RiskResult::price_band: return "PRICE_BAND";
        case RiskResult::bad_price:  return "BAD_PRICE";
    }
    return "?";
}

class RiskEngine {
public:
    void set_limits(AccountId acct, const RiskLimits& lim) { m_lim[acct] = lim; }
    const RiskLimits* limits(AccountId acct) const {
        auto it = m_lim.find(acct);
        return it == m_lim.end() ? nullptr : &it->second;
    }

    // ref_px: a reference price for banding (e.g. last trade or mid). 0 = skip band.
    // current_pos: signed current position in the symbol for this account.
    RiskResult check(const struct NewOrderView& v) const;

private:
    std::unordered_map<AccountId, RiskLimits> m_lim;
};

// A minimal view of the order for the risk check (decouples risk from book).
struct NewOrderView {
    AccountId account;
    Side      side;
    Price     px;        // 0 for market
    Qty       qty;
    bool      market;
    Price     ref_px;    // for band check; 0 to skip
    Qty       current_pos; // signed
    const RiskLimits* lim;
};

inline RiskResult check_risk(const NewOrderView& v) {
    if (!v.lim) return RiskResult::ok;
    const RiskLimits& L = *v.lim;
    if (!v.market && v.px <= 0) return RiskResult::bad_price;
    if (L.max_order_qty && v.qty > L.max_order_qty) return RiskResult::qty;
    if (L.max_order_notional && !v.market) {
        if ((Notional)v.px * v.qty > L.max_order_notional) return RiskResult::notional;
    }
    if (L.max_position) {
        Qty signed_qty = (v.side == Side::buy) ? v.qty : -v.qty;
        Qty projected = v.current_pos + signed_qty;
        if (std::llabs(projected) > L.max_position) return RiskResult::position;
    }
    if (L.price_band_bps && v.ref_px > 0 && !v.market) {
        double band = (double)v.ref_px * L.price_band_bps / 10000.0;
        if ((double)v.px > v.ref_px + band || (double)v.px < v.ref_px - band)
            return RiskResult::price_band;
    }
    return RiskResult::ok;
}

inline RiskResult RiskEngine::check(const NewOrderView& v) const { return check_risk(v); }

} // namespace mb

#endif // MATCHBOX_RISK_H
