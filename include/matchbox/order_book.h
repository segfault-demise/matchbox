#ifndef MATCHBOX_ORDER_BOOK_H
#define MATCHBOX_ORDER_BOOK_H

// =============================================================================
// Single-symbol limit order book and matching engine.
//
// Features
//   * Order types: LIMIT, MARKET, STOP, STOP_LIMIT
//   * Time in force: GTC, DAY, IOC, FOK
//   * post-only (maker-only) orders
//   * Self-trade prevention (STP): none / cancel resting / cancel incoming /
//     decrement both
//   * Matching policy per book: strict FIFO price-time, or PRO_RATA with time
//     tie-break
//   * Stop / stop-limit triggering driven by the last trade price, with
//     cascade support
//   * Emits FIX-style ExecReports for every state transition and TradePrints
//     for the public tape
//
// Data structures (one source of truth)
//   * std::map<Price, Level> per side (best bid = last key, best ask = first)
//   * unordered_map<OrderId, Resting> for O(1) lookup/cancel
//   * each Level holds a std::list<OrderId> in time priority; each resting
//     order caches its iterator for O(1) removal
// =============================================================================

#include "matchbox/types.h"

#include <list>
#include <map>
#include <unordered_map>
#include <vector>

namespace mb {

// Monotonic sequence + logical clock, shared across the exchange so that event
// ordering is global and deterministic (the basis of replay).
struct Sequencer {
    Seq seq = 0;
    Ts  ts  = 0;
    Seq next_seq() { return ++seq; }
    Ts  now() const { return ts; }
    void advance(Ts dt) { ts += dt; }
    void set_time(Ts t) { ts = t; }
};

// Inbound "new order" command.
struct NewOrder {
    OrderId   id        = kNoOrder;
    ClOrdId   cl        = 0;
    AccountId account   = 0;
    Side      side      = Side::buy;
    OrdType   type      = OrdType::limit;
    TIF       tif       = TIF::gtc;
    Price     px        = 0;     // limit price (ignored for market)
    Qty       qty       = 0;
    Price     stop_px   = 0;     // trigger price for stop / stop_limit
    bool      post_only = false;
    STP       stp       = STP::none;
};

class OrderBook {
public:
    struct Resting {
        OrderId   id = 0; ClOrdId cl = 0; AccountId account = 0;
        Side      side = Side::buy; Price px = 0; Qty leaves = 0; Qty orig = 0;
        TIF       tif = TIF::gtc; Seq arrival = 0;
        std::list<OrderId>::iterator pos{};
    };

    OrderBook(SymbolId symbol, Sequencer& seq,
              std::vector<ExecReport>& reports, std::vector<TradePrint>& tape,
              MatchPolicy policy = MatchPolicy::fifo)
        : m_symbol(symbol), m_seq(seq), m_reports(reports), m_tape(tape),
          m_policy(policy) {}

    SymbolId    symbol() const { return m_symbol; }
    MatchPolicy policy() const { return m_policy; }

    // ----- top of book / depth -----
    bool  has_bid() const { return !m_bids.empty(); }
    bool  has_ask() const { return !m_asks.empty(); }
    Price best_bid() const { return std::prev(m_bids.end())->first; }
    Price best_ask() const { return m_asks.begin()->first; }
    Qty   best_bid_qty() const { return std::prev(m_bids.end())->second.total; }
    Qty   best_ask_qty() const { return m_asks.begin()->second.total; }
    Price last_trade_px() const { return m_last_px; }
    bool  has_last() const { return m_has_last; }

    std::size_t num_orders() const { return m_orders.size(); }
    std::size_t num_bid_levels() const { return m_bids.size(); }
    std::size_t num_ask_levels() const { return m_asks.size(); }
    std::size_t num_pending_stops() const { return m_buy_stops_count + m_sell_stops_count; }

    struct DepthLevel { Price px; Qty qty; int orders; };
    void depth(Side side, int n, std::vector<DepthLevel>& out) const;

    const Resting* find(OrderId id) const {
        auto it = m_orders.find(id);
        return it == m_orders.end() ? nullptr : &it->second;
    }

    // ----- commands -----
    void submit(const NewOrder& cmd);
    bool cancel(OrderId id, AccountId account, bool require_account = true);
    bool amend(OrderId id, AccountId account, Price new_px, Qty new_qty);
    int  expire_day_orders();
    void clear();

private:
    struct Level {
        Price px = 0;
        Qty   total = 0;
        std::list<OrderId> fifo; // time priority, oldest at front
    };
    using Book = std::map<Price, Level>;

    // In-flight aggressor.
    struct Taker {
        OrderId id; ClOrdId cl; AccountId account; Side side;
        Price px; Qty leaves; Qty orig; bool market; STP stp;
        Qty cum = 0;
    };

    // emit helpers
    ExecReport& emit(ExecType et, OrdStatus st);
    void emit_reject(const NewOrder& c, const char* why);
    void emit_accept(const NewOrder& c, Qty leaves, OrdStatus st);
    void emit_taker_trade(const Taker& t, Price px, Qty qty, OrderId contra);
    void emit_maker_trade(const Resting& m, Price px, Qty qty, OrderId contra);
    void emit_cancel(const Resting& r, ExecType et, const char* why);

    Book& book_for(Side s)     { return s == Side::buy ? m_bids : m_asks; }
    Book& opp_book_for(Side s) { return s == Side::buy ? m_asks : m_bids; }

    static bool crosses(Side aggressor, Price limit, bool market, Price level_px) {
        if (market) return true;
        return aggressor == Side::buy ? (limit >= level_px) : (limit <= level_px);
    }
    Book::iterator best_of(Book& b, Side resting_side) {
        return resting_side == Side::buy ? std::prev(b.end()) : b.begin();
    }

    Qty marketable_qty(Side aggressor, Price limit, bool market,
                       AccountId acct, bool exclude_self) const;

    void match_fifo(Taker& t);
    void match_pro_rata(Taker& t);
    void rest_taker_remainder(const Taker& t);
    void record_trade(Price px, Qty qty, Side aggressor);
    void remove_resting(Resting& r);

    void place_stop(const NewOrder& c);
    void check_stop_triggers();

private:
    SymbolId                 m_symbol;
    Sequencer&               m_seq;
    std::vector<ExecReport>& m_reports;
    std::vector<TradePrint>& m_tape;
    MatchPolicy              m_policy;

    Book m_bids;
    Book m_asks;
    std::unordered_map<OrderId, Resting> m_orders;

    std::map<Price, std::vector<NewOrder>> m_buy_stops;   // ascending
    std::map<Price, std::vector<NewOrder>> m_sell_stops;  // ascending
    std::size_t m_buy_stops_count = 0;
    std::size_t m_sell_stops_count = 0;

    Price m_last_px = 0;
    bool  m_has_last = false;
    bool  m_in_trigger = false;
};

} // namespace mb

#endif // MATCHBOX_ORDER_BOOK_H
