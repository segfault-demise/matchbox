#include "matchbox/order_book.h"

#include <algorithm>
#include <cassert>

namespace mb {

// ----- emit helpers ---------------------------------------------------------

ExecReport& OrderBook::emit(ExecType et, OrdStatus st) {
    m_reports.emplace_back();
    ExecReport& r = m_reports.back();
    r.exec_type = et; r.status = st; r.symbol = m_symbol;
    r.ts = m_seq.now(); r.seq = m_seq.next_seq();
    return r;
}

void OrderBook::emit_reject(const NewOrder& c, const char* why) {
    ExecReport& r = emit(ExecType::rejected, OrdStatus::rejected);
    r.order_id = c.id; r.cl_ord_id = c.cl; r.account = c.account;
    r.side = c.side; r.order_px = c.px; r.order_qty = c.qty;
    r.leaves_qty = 0; r.text = why;
}

void OrderBook::emit_accept(const NewOrder& c, Qty leaves, OrdStatus st) {
    ExecReport& r = emit(ExecType::accepted, st);
    r.order_id = c.id; r.cl_ord_id = c.cl; r.account = c.account;
    r.side = c.side; r.order_px = c.px; r.order_qty = c.qty;
    r.cum_qty = c.qty - leaves; r.leaves_qty = leaves;
}

void OrderBook::emit_taker_trade(const Taker& t, Price px, Qty qty, OrderId contra) {
    ExecReport& r = emit(ExecType::trade,
                         t.leaves == 0 ? OrdStatus::filled : OrdStatus::partially_filled);
    r.order_id = t.id; r.cl_ord_id = t.cl; r.account = t.account;
    r.side = t.side; r.order_px = t.px; r.order_qty = t.orig;
    r.last_px = px; r.last_qty = qty; r.contra = contra;
    r.cum_qty = t.cum; r.leaves_qty = t.leaves;
}

void OrderBook::emit_maker_trade(const Resting& m, Price px, Qty qty, OrderId contra) {
    ExecReport& r = emit(ExecType::trade,
                         m.leaves == 0 ? OrdStatus::filled : OrdStatus::partially_filled);
    r.order_id = m.id; r.cl_ord_id = m.cl; r.account = m.account;
    r.side = m.side; r.order_px = m.px; r.order_qty = m.orig;
    r.last_px = px; r.last_qty = qty; r.contra = contra;
    r.cum_qty = m.orig - m.leaves; r.leaves_qty = m.leaves;
}

void OrderBook::emit_cancel(const Resting& r0, ExecType et, const char* why) {
    ExecReport& r = emit(et, et == ExecType::stp_canceled ? OrdStatus::canceled
                                                          : OrdStatus::canceled);
    r.order_id = r0.id; r.cl_ord_id = r0.cl; r.account = r0.account;
    r.side = r0.side; r.order_px = r0.px; r.order_qty = r0.orig;
    r.cum_qty = r0.orig - r0.leaves; r.leaves_qty = 0;
    if (why) r.text = why;
}

// ----- queries --------------------------------------------------------------

void OrderBook::depth(Side side, int n, std::vector<DepthLevel>& out) const {
    out.clear();
    if (side == Side::buy) {
        for (auto it = m_bids.rbegin(); it != m_bids.rend() && (int)out.size() < n; ++it)
            out.push_back({it->first, it->second.total, (int)it->second.fifo.size()});
    } else {
        for (auto it = m_asks.begin(); it != m_asks.end() && (int)out.size() < n; ++it)
            out.push_back({it->first, it->second.total, (int)it->second.fifo.size()});
    }
}

Qty OrderBook::marketable_qty(Side aggressor, Price limit, bool market,
                              AccountId acct, bool exclude_self) const {
    Qty total = 0;
    const Book& opp = (aggressor == Side::buy) ? m_asks : m_bids;
    auto consider = [&](const Level& lvl) {
        if (!exclude_self) { total += lvl.total; return; }
        for (OrderId oid : lvl.fifo) {
            const Resting& o = m_orders.at(oid);
            if (o.account != acct) total += o.leaves;
        }
    };
    if (aggressor == Side::buy) {
        for (auto it = opp.begin(); it != opp.end(); ++it) {
            if (!crosses(aggressor, limit, market, it->first)) break;
            consider(it->second);
        }
    } else {
        for (auto it = opp.rbegin(); it != opp.rend(); ++it) {
            if (!crosses(aggressor, limit, market, it->first)) break;
            consider(it->second);
        }
    }
    return total;
}

// ----- internals ------------------------------------------------------------

void OrderBook::record_trade(Price px, Qty qty, Side aggressor) {
    TradePrint tp;
    tp.symbol = m_symbol; tp.price = px; tp.qty = qty; tp.aggressor = aggressor;
    tp.ts = m_seq.now(); tp.seq = m_seq.next_seq();
    m_tape.push_back(tp);
    m_last_px = px; m_has_last = true;
}

void OrderBook::remove_resting(Resting& r) {
    Book& b = book_for(r.side);
    auto lit = b.find(r.px);
    assert(lit != b.end());
    Level& lvl = lit->second;
    lvl.total -= r.leaves;
    lvl.fifo.erase(r.pos);
    if (lvl.fifo.empty()) b.erase(lit);
    m_orders.erase(r.id);
}

void OrderBook::rest_taker_remainder(const Taker& t) {
    Book& b = book_for(t.side);
    auto [lit, created] = b.try_emplace(t.px);
    Level& lvl = lit->second;
    if (created) lvl.px = t.px;
    auto pos = lvl.fifo.insert(lvl.fifo.end(), t.id);
    lvl.total += t.leaves;

    Resting r;
    r.id = t.id; r.cl = t.cl; r.account = t.account; r.side = t.side;
    r.px = t.px; r.leaves = t.leaves; r.orig = t.orig; r.tif = TIF::gtc;
    r.arrival = m_seq.seq; r.pos = pos;
    m_orders.emplace(t.id, r);
}

// FIFO matching with full STP support.
void OrderBook::match_fifo(Taker& t) {
    Book& opp = opp_book_for(t.side);
    const Side resting_side = opposite(t.side);

    while (t.leaves > 0 && !opp.empty()) {
        auto lit = best_of(opp, resting_side);
        Level& lvl = lit->second;
        if (!crosses(t.side, t.px, t.market, lvl.px)) break;

        auto fit = lvl.fifo.begin();
        while (t.leaves > 0 && fit != lvl.fifo.end()) {
            OrderId mid = *fit;
            Resting& maker = m_orders.at(mid);

            // ---- self-trade prevention ----
            if (t.stp != STP::none && maker.account == t.account) {
                if (t.stp == STP::cancel_resting) {
                    emit_cancel(maker, ExecType::stp_canceled, "STP cancel resting");
                    lvl.total -= maker.leaves;
                    auto del = fit++; lvl.fifo.erase(del); m_orders.erase(mid);
                    continue;
                }
                if (t.stp == STP::cancel_incoming) {
                    // kill remainder of incoming
                    ExecReport& r = emit(ExecType::stp_canceled, OrdStatus::canceled);
                    r.order_id = t.id; r.cl_ord_id = t.cl; r.account = t.account;
                    r.side = t.side; r.order_px = t.px; r.order_qty = t.orig;
                    r.cum_qty = t.cum; r.leaves_qty = 0; r.text = "STP cancel incoming";
                    t.leaves = 0;
                    break;
                }
                // cancel_both: decrement the overlap from both
                Qty overlap = std::min(t.leaves, maker.leaves);
                maker.leaves -= overlap; lvl.total -= overlap;
                t.leaves -= overlap;
                emit_cancel(maker, ExecType::stp_canceled, "STP decrement both");
                {
                    ExecReport& r = emit(ExecType::stp_canceled, OrdStatus::canceled);
                    r.order_id = t.id; r.cl_ord_id = t.cl; r.account = t.account;
                    r.side = t.side; r.order_px = t.px; r.order_qty = t.orig;
                    r.cum_qty = t.cum; r.leaves_qty = t.leaves; r.text = "STP decrement both";
                }
                if (maker.leaves == 0) { auto del = fit++; lvl.fifo.erase(del); m_orders.erase(mid); }
                continue;
            }

            // ---- normal fill at maker price ----
            Qty trd = std::min(t.leaves, maker.leaves);
            record_trade(lvl.px, trd, t.side);

            t.leaves -= trd; t.cum += trd;
            maker.leaves -= trd; lvl.total -= trd;

            emit_taker_trade(t, lvl.px, trd, mid);
            emit_maker_trade(maker, lvl.px, trd, t.id);

            if (maker.leaves == 0) { auto del = fit++; lvl.fifo.erase(del); m_orders.erase(mid); }
        }
        if (lvl.fifo.empty()) opp.erase(lit);
    }
}

// Pro-rata: proportional allocation within a level, time priority breaks the
// allocation remainder. STP::cancel_resting pre-filters same-account makers;
// other STP modes fall back to none within pro-rata (documented).
void OrderBook::match_pro_rata(Taker& t) {
    Book& opp = opp_book_for(t.side);
    const Side resting_side = opposite(t.side);

    while (t.leaves > 0 && !opp.empty()) {
        auto lit = best_of(opp, resting_side);
        Level& lvl = lit->second;
        if (!crosses(t.side, t.px, t.market, lvl.px)) break;

        // optional STP pre-filter
        if (t.stp == STP::cancel_resting) {
            for (auto fit = lvl.fifo.begin(); fit != lvl.fifo.end();) {
                Resting& mk = m_orders.at(*fit);
                if (mk.account == t.account) {
                    emit_cancel(mk, ExecType::stp_canceled, "STP cancel resting");
                    lvl.total -= mk.leaves;
                    OrderId d = *fit; fit = lvl.fifo.erase(fit); m_orders.erase(d);
                } else ++fit;
            }
            if (lvl.fifo.empty()) { opp.erase(lit); continue; }
        }

        Qty elig_total = lvl.total;
        if (elig_total == 0) { opp.erase(lit); continue; }
        Qty take = std::min(t.leaves, elig_total);

        // floor allocation proportional to leaves
        std::vector<std::pair<OrderId, Qty>> alloc;
        alloc.reserve(lvl.fifo.size());
        Qty allocated = 0;
        for (OrderId mid : lvl.fifo) {
            Resting& mk = m_orders.at(mid);
            Qty a = (Qty)((__int128)take * mk.leaves / elig_total);
            alloc.push_back({mid, a});
            allocated += a;
        }
        // remainder lots distributed by time priority (front first)
        Qty rem = take - allocated;
        for (auto& pr : alloc) { if (rem == 0) break; pr.second += 1; --rem; }

        for (auto& pr : alloc) {
            if (pr.second == 0) continue;
            Resting& mk = m_orders.at(pr.first);
            Qty trd = std::min(pr.second, mk.leaves);
            if (trd == 0) continue;
            record_trade(lvl.px, trd, t.side);
            t.leaves -= trd; t.cum += trd;
            mk.leaves -= trd; lvl.total -= trd;
            emit_taker_trade(t, lvl.px, trd, pr.first);
            emit_maker_trade(mk, lvl.px, trd, t.id);
        }
        // sweep fully-filled makers
        for (auto fit = lvl.fifo.begin(); fit != lvl.fifo.end();) {
            Resting& mk = m_orders.at(*fit);
            if (mk.leaves == 0) { OrderId d = *fit; fit = lvl.fifo.erase(fit); m_orders.erase(d); }
            else ++fit;
        }
        if (lvl.fifo.empty()) opp.erase(lit);
        if (t.leaves == take && lvl.total == 0) {} // progress guaranteed
        if (take == 0) break;
    }
}

// ----- stops ----------------------------------------------------------------

void OrderBook::place_stop(const NewOrder& c) {
    if (c.side == Side::buy) { m_buy_stops[c.stop_px].push_back(c); ++m_buy_stops_count; }
    else                     { m_sell_stops[c.stop_px].push_back(c); ++m_sell_stops_count; }
    emit_accept(c, c.qty, OrdStatus::new_);
}

void OrderBook::check_stop_triggers() {
    if (m_in_trigger || !m_has_last) return;
    m_in_trigger = true;

    std::vector<NewOrder> fired;

    // buy stops trigger when price rises to/through stop (low stops first)
    while (!m_buy_stops.empty()) {
        auto it = m_buy_stops.begin();
        if (it->first > m_last_px) break;
        for (auto& o : it->second) { fired.push_back(o); --m_buy_stops_count; }
        m_buy_stops.erase(it);
    }
    // sell stops trigger when price falls to/through stop (high stops first)
    while (!m_sell_stops.empty()) {
        auto it = std::prev(m_sell_stops.end());
        if (it->first < m_last_px) break;
        for (auto& o : it->second) { fired.push_back(o); --m_sell_stops_count; }
        m_sell_stops.erase(it);
    }

    for (NewOrder o : fired) {
        ExecReport& r = emit(ExecType::triggered, OrdStatus::triggered);
        r.order_id = o.id; r.cl_ord_id = o.cl; r.account = o.account;
        r.side = o.side; r.order_px = o.px; r.order_qty = o.qty;
        r.leaves_qty = o.qty; r.text = "stop triggered";
        // convert
        o.type = (o.type == OrdType::stop) ? OrdType::market : OrdType::limit;
        if (o.type == OrdType::market) o.tif = TIF::ioc; // protect: don't rest a market
        submit(o); // may cascade; m_in_trigger guards re-entry into this fn
    }
    m_in_trigger = false;
    if (!fired.empty()) check_stop_triggers(); // re-check after cascade settles
}

// ----- commands -------------------------------------------------------------

void OrderBook::submit(const NewOrder& c) {
    if (c.qty <= 0) { emit_reject(c, "qty must be > 0"); return; }
    if (c.id != kNoOrder && m_orders.count(c.id)) { emit_reject(c, "duplicate order id"); return; }

    if (c.type == OrdType::stop || c.type == OrdType::stop_limit) {
        if (c.stop_px <= 0) { emit_reject(c, "stop price required"); return; }
        place_stop(c);
        return;
    }

    const bool market = (c.type == OrdType::market);

    // post-only: reject if it would take liquidity
    if (c.post_only) {
        if (market) { emit_reject(c, "post_only cannot be market"); return; }
        Qty m = marketable_qty(c.side, c.px, false, c.account, false);
        if (m > 0) { emit_reject(c, "post_only would cross"); return; }
    }

    // fill-or-kill: must be completely fillable now
    if (c.tif == TIF::fok) {
        bool exclude_self = (c.stp != STP::none);
        Qty avail = marketable_qty(c.side, c.px, market, c.account, exclude_self);
        if (avail < c.qty) { emit_reject(c, "FOK not fully fillable"); return; }
    }

    Taker t{c.id, c.cl, c.account, c.side, c.px, c.qty, c.qty, market, c.stp, 0};

    if (m_policy == MatchPolicy::fifo) match_fifo(t);
    else                               match_pro_rata(t);

    // disposition of the remainder
    if (t.leaves > 0) {
        const bool kill = market || c.tif == TIF::ioc || c.tif == TIF::fok;
        if (kill) {
            ExecReport& r = emit(ExecType::canceled,
                                 t.cum > 0 ? OrdStatus::canceled : OrdStatus::canceled);
            r.order_id = c.id; r.cl_ord_id = c.cl; r.account = c.account;
            r.side = c.side; r.order_px = c.px; r.order_qty = c.qty;
            r.cum_qty = t.cum; r.leaves_qty = 0;
            r.text = market ? "market remainder canceled" : "IOC remainder canceled";
        } else {
            rest_taker_remainder(t);
            emit_accept(c, t.leaves,
                        t.cum > 0 ? OrdStatus::partially_filled : OrdStatus::new_);
            // record TIF on the resting order
            m_orders.at(c.id).tif = c.tif;
        }
    } else if (t.cum > 0) {
        // fully filled by aggressing; final state already reported via trades.
    } else {
        // nothing matched, nothing rested (shouldn't happen for limit GTC)
    }

    check_stop_triggers();
}

bool OrderBook::cancel(OrderId id, AccountId account, bool require_account) {
    auto it = m_orders.find(id);
    if (it == m_orders.end()) return false;
    Resting& r = it->second;
    if (require_account && r.account != account) return false;
    emit_cancel(r, ExecType::canceled, "user cancel");
    remove_resting(r);
    return true;
}

bool OrderBook::amend(OrderId id, AccountId account, Price new_px, Qty new_qty) {
    auto it = m_orders.find(id);
    if (it == m_orders.end()) return false;
    Resting& r = it->second;
    if (r.account != account) return false;
    if (new_qty <= 0) return false;

    const bool qty_down_same_px = (new_px == r.px) && (new_qty <= r.orig)
                                  && (new_qty <= r.leaves + (r.orig - r.leaves));
    // Pure qty reduction at same price keeps time priority.
    if (new_px == r.px && new_qty < r.leaves + (r.orig - r.leaves) && new_qty >= (r.orig - r.leaves)) {
        Qty already_filled = r.orig - r.leaves;
        Qty new_leaves = new_qty - already_filled;
        if (new_leaves <= r.leaves) {
            Book& b = book_for(r.side);
            Level& lvl = b.at(r.px);
            lvl.total -= (r.leaves - new_leaves);
            r.leaves = new_leaves; r.orig = new_qty;
            ExecReport& rep = emit(ExecType::replaced, OrdStatus::replaced);
            rep.order_id = r.id; rep.cl_ord_id = r.cl; rep.account = r.account;
            rep.side = r.side; rep.order_px = r.px; rep.order_qty = r.orig;
            rep.cum_qty = already_filled; rep.leaves_qty = r.leaves;
            return true;
        }
    }
    (void)qty_down_same_px;

    // Otherwise cancel/replace: lose priority, re-cross at the new price.
    NewOrder repl;
    repl.id = id; repl.cl = r.cl; repl.account = r.account; repl.side = r.side;
    repl.type = OrdType::limit; repl.tif = r.tif; repl.px = new_px; repl.qty = new_qty;
    ExecReport& rep = emit(ExecType::replaced, OrdStatus::replaced);
    rep.order_id = r.id; rep.cl_ord_id = r.cl; rep.account = r.account;
    rep.side = r.side; rep.order_px = new_px; rep.order_qty = new_qty;
    rep.leaves_qty = new_qty;
    remove_resting(r);
    submit(repl);
    return true;
}

int OrderBook::expire_day_orders() {
    std::vector<OrderId> victims;
    for (auto& [id, r] : m_orders) if (r.tif == TIF::day) victims.push_back(id);
    for (OrderId id : victims) {
        Resting& r = m_orders.at(id);
        emit_cancel(r, ExecType::expired, "DAY expiry");
        m_reports.back().status = OrdStatus::expired;
        remove_resting(r);
    }
    return (int)victims.size();
}

void OrderBook::clear() {
    m_bids.clear(); m_asks.clear(); m_orders.clear();
    m_buy_stops.clear(); m_sell_stops.clear();
    m_buy_stops_count = m_sell_stops_count = 0;
    m_last_px = 0; m_has_last = false; m_in_trigger = false;
}

} // namespace mb
