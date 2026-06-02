#include "mbo.h"

#include <algorithm>
#include <cassert>
#include <iostream>

namespace mbo {

// ---------------------------------------------------------------------------
// to_string helpers
// ---------------------------------------------------------------------------
const char* to_string(BookSide s) {
    return s == BookSide::bid ? "BID" : "ASK";
}
const char* to_string(AggressorSide s) {
    switch (s) {
        case AggressorSide::buy:  return "BUY";
        case AggressorSide::sell: return "SELL";
        default:                  return "NONE";
    }
}

// ===========================================================================
// HalfBook
// ===========================================================================

// Best level: largest price for bids, smallest for asks. The map is ascending,
// so bids look at the last element and asks at the first.
std::map<Price, Level>::iterator HalfBook::best_it() {
    if (m_levels.empty()) return m_levels.end();
    return m_side == BookSide::bid ? std::prev(m_levels.end()) : m_levels.begin();
}
std::map<Price, Level>::const_iterator HalfBook::best_it() const {
    if (m_levels.empty()) return m_levels.end();
    return m_side == BookSide::bid ? std::prev(m_levels.end()) : m_levels.begin();
}

const Level* HalfBook::best_level() const {
    auto it = best_it();
    return it == m_levels.end() ? nullptr : &it->second;
}

const Level* HalfBook::level_at(Price px) const {
    auto it = m_levels.find(px);
    return it == m_levels.end() ? nullptr : &it->second;
}

const OrderInfo* HalfBook::find(ExchOrderID id) const {
    auto it = m_orders.find(id);
    return it == m_orders.end() ? nullptr : &it->second;
}

void HalfBook::rest_order(ExchOrderID id, Price px, Size qty) {
    // Find or create the level for this price.
    auto [lvl_it, created] = m_levels.try_emplace(px);
    Level& lvl = lvl_it->second;
    if (created) {
        lvl.px   = px;
        lvl.side = m_side;
    }
    // Append to FIFO (time priority: newest at back).
    auto pos = lvl.fifo.insert(lvl.fifo.end(), id);
    lvl.total_qty += qty;

    OrderInfo info;
    info.id   = id;
    info.px   = px;
    info.qty  = qty;
    info.side = m_side;
    info.pos  = pos;
    m_orders.emplace(id, info);
    ++m_total_orders;
}

bool HalfBook::cancel(ExchOrderID id) {
    auto oit = m_orders.find(id);
    if (oit == m_orders.end()) return false;

    OrderInfo& o = oit->second;
    auto lit = m_levels.find(o.px);
    assert(lit != m_levels.end() && "order references a non-existent level");
    Level& lvl = lit->second;

    lvl.total_qty -= o.qty;
    lvl.fifo.erase(o.pos);          // O(1) thanks to the stored iterator
    if (lvl.fifo.empty()) m_levels.erase(lit);

    m_orders.erase(oit);
    --m_total_orders;
    return true;
}

bool HalfBook::amend_qty_same_price(ExchOrderID id, Size new_qty) {
    auto oit = m_orders.find(id);
    if (oit == m_orders.end()) return false;

    OrderInfo& o = oit->second;
    auto lit = m_levels.find(o.px);
    assert(lit != m_levels.end());
    Level& lvl = lit->second;

    const Size delta = new_qty - o.qty;
    lvl.total_qty += delta;

    // Increasing displayed qty loses time priority -> move to back of FIFO.
    // Decreasing keeps priority. (Matches typical exchange behaviour, e.g. NSE.)
    if (delta > 0) {
        lvl.fifo.erase(o.pos);
        o.pos = lvl.fifo.insert(lvl.fifo.end(), id);
    }
    o.qty = new_qty;
    return true;
}

Volume HalfBook::cross(BookSide aggressor_side, Price px, Size& qty,
                       ExchOrderID aggressor_id, std::vector<Trade>& out_trades) {
    Volume traded_volume = 0;

    while (qty > 0 && !m_levels.empty()) {
        auto lit = best_it();
        Level& lvl = lit->second;

        // Does the aggressor's limit reach this resting level?
        //   incoming BUY  crosses ASK  when  px >= ask_px
        //   incoming SELL crosses BID  when  px <= bid_px
        const bool crosses = (aggressor_side == BookSide::bid)
                                 ? (px >= lvl.px)
                                 : (px <= lvl.px);
        if (!crosses) break;

        // Match FIFO within the level.
        while (qty > 0 && !lvl.fifo.empty()) {
            ExchOrderID maker_id = lvl.fifo.front();
            auto mit = m_orders.find(maker_id);
            assert(mit != m_orders.end());
            OrderInfo& maker = mit->second;

            const Size trd = std::min(qty, maker.qty);

            Trade t;
            t.price = lvl.px;                 // trade at maker (resting) price
            t.qty   = trd;
            if (aggressor_side == BookSide::bid) {
                t.buy_order_id  = aggressor_id;
                t.sell_order_id = maker_id;
                t.aggressor     = AggressorSide::buy;
            } else {
                t.buy_order_id  = maker_id;
                t.sell_order_id = aggressor_id;
                t.aggressor     = AggressorSide::sell;
            }
            out_trades.push_back(t);

            traded_volume += lvl.px * trd;
            qty           -= trd;
            maker.qty     -= trd;
            lvl.total_qty -= trd;

            if (maker.qty == 0) {
                lvl.fifo.pop_front();
                m_orders.erase(mit);
                --m_total_orders;
            }
        }

        if (lvl.fifo.empty()) m_levels.erase(lit);
    }
    return traded_volume;
}

void HalfBook::top_levels(int depth, std::vector<LevelView>& out) const {
    out.clear();
    if (depth <= 0) return;

    if (m_side == BookSide::bid) {
        // best = highest -> iterate descending
        for (auto it = m_levels.rbegin();
             it != m_levels.rend() && static_cast<int>(out.size()) < depth; ++it) {
            out.push_back({it->second.px, it->second.total_qty, it->second.num_orders()});
        }
    } else {
        for (auto it = m_levels.begin();
             it != m_levels.end() && static_cast<int>(out.size()) < depth; ++it) {
            out.push_back({it->second.px, it->second.total_qty, it->second.num_orders()});
        }
    }
}

void HalfBook::clear() {
    m_levels.clear();
    m_orders.clear();
    m_total_orders = 0;
}

// ===========================================================================
// BookMBO
// ===========================================================================

OpResult BookMBO::add_order(BookSide side, ExchOrderID id, Price px, Size qty) {
    if (qty <= 0)               return OpResult::rejected_bad_qty;
    if (find_order(id))         return OpResult::rejected_duplicate_id;

    // Cross against the opposite book first.
    Size remaining = qty;
    HalfBook& opp = book(side == BookSide::bid ? BookSide::ask : BookSide::bid);
    opp.cross(side, px, remaining, id, m_trades);

    // Rest any residual on our own side.
    if (remaining > 0) {
        book(side).rest_order(id, px, remaining);
    }
    return OpResult::ok;
}

OpResult BookMBO::amend_order(BookSide side, ExchOrderID id, Price new_px, Size new_qty) {
    if (new_qty <= 0) return OpResult::rejected_bad_qty;

    const OrderInfo* existing = book(side).find(id);
    if (!existing) return OpResult::rejected_unknown_id;

    if (new_px == existing->px) {
        // Pure qty change at same price: never crosses (price unchanged).
        book(side).amend_qty_same_price(id, new_qty);
        return OpResult::ok;
    }

    // Price change == lose priority + possibly re-aggress. Cancel then re-add
    // so the new price runs through the crossing path.
    book(side).cancel(id);
    return add_order(side, id, new_px, new_qty);
}

OpResult BookMBO::cancel_order(BookSide side, ExchOrderID id) {
    return book(side).cancel(id) ? OpResult::ok : OpResult::rejected_unknown_id;
}

// --- queries ---------------------------------------------------------------

Price BookMBO::best_bid() const { assert(has_best_bid()); return m_bid.best_level()->px; }
Price BookMBO::best_ask() const { assert(has_best_ask()); return m_ask.best_level()->px; }
Size  BookMBO::best_bid_qty() const { assert(has_best_bid()); return m_bid.best_level()->total_qty; }
Size  BookMBO::best_ask_qty() const { assert(has_best_ask()); return m_ask.best_level()->total_qty; }

bool BookMBO::spread(Price& out) const {
    if (!has_best_bid() || !has_best_ask()) return false;
    out = best_ask() - best_bid();
    return true;
}

bool BookMBO::mid(double& out) const {
    if (!has_best_bid() || !has_best_ask()) return false;
    out = (static_cast<double>(best_bid()) + static_cast<double>(best_ask())) / 2.0;
    return true;
}

bool BookMBO::in_cross_state() const {
    return has_best_bid() && has_best_ask() && best_bid() >= best_ask();
}

L1Snapshot BookMBO::l1_snapshot() const {
    L1Snapshot s;
    if (const Level* b = m_bid.best_level()) {
        s.has_bid = true; s.bid_px = b->px; s.bid_qty = b->total_qty;
    }
    if (const Level* a = m_ask.best_level()) {
        s.has_ask = true; s.ask_px = a->px; s.ask_qty = a->total_qty;
    }
    return s;
}

void BookMBO::lx_snapshot(int depth,
                          std::vector<LevelView>& bids_out,
                          std::vector<LevelView>& asks_out) const {
    m_bid.top_levels(depth, bids_out);
    m_ask.top_levels(depth, asks_out);
}

const OrderInfo* BookMBO::find_order(ExchOrderID id) const {
    if (const OrderInfo* o = m_bid.find(id)) return o;
    return m_ask.find(id);
}

BookMBO::Stats BookMBO::stats() const {
    Stats s;
    s.live_orders  = m_bid.num_orders() + m_ask.num_orders();
    s.bid_levels   = m_bid.num_levels();
    s.ask_levels   = m_ask.num_levels();
    s.total_trades = m_trades.size();
    for (const Trade& t : m_trades) s.total_traded_qty += t.qty;
    return s;
}

void BookMBO::clear() {
    m_bid.clear();
    m_ask.clear();
    m_trades.clear();
}

void BookMBO::print() const {
    std::vector<LevelView> bids, asks;
    lx_snapshot(10, bids, asks);

    std::cout << "        ===== ORDER BOOK =====\n";
    std::cout << "   px        qty   #ord   |   px        qty   #ord\n";
    std::cout << "        ---- BIDS ----     |       ---- ASKS ----\n";

    const std::size_t rows = std::max(bids.size(), asks.size());
    for (std::size_t i = 0; i < rows; ++i) {
        char line[160];
        char bidbuf[64] = "                        ";
        char askbuf[64] = "";
        if (i < bids.size())
            std::snprintf(bidbuf, sizeof(bidbuf), "%6lld %10lld %4d",
                          (long long)bids[i].px, (long long)bids[i].qty, bids[i].num_orders);
        if (i < asks.size())
            std::snprintf(askbuf, sizeof(askbuf), "%6lld %10lld %4d",
                          (long long)asks[i].px, (long long)asks[i].qty, asks[i].num_orders);
        std::snprintf(line, sizeof(line), "%-24s |   %s", bidbuf, askbuf);
        std::cout << line << "\n";
    }
    if (rows == 0) std::cout << "        (empty)\n";
    std::cout << "        ======================\n";
}

} // namespace mbo
