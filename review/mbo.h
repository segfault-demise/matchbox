#ifndef MBO_ENGINE_H
#define MBO_ENGINE_H

// =============================================================================
// Market-By-Order (MBO) order book engine.
//
// This is a clean, self-contained re-implementation of the matching core that
// was extracted from a larger production feed-replay system. It preserves the
// observable matching *behaviour* (FIFO within a price level, price-time
// priority across levels, maker-priced trades, multi-level sweeps) while
// dropping the exchange-specific wire/tick/proxy plumbing that depended on
// proprietary headers and could not compile or be exercised standalone.
//
// Design:
//   * Orders live in one hash map (id -> OrderInfo) for O(1) lookup/cancel.
//   * Each side (bid/ask) keeps its price levels in a std::map keyed by raw
//     price (ascending). Best bid = largest key, best ask = smallest key.
//   * Each Level holds a std::list<ExchOrderID> in time priority (FIFO). Every
//     OrderInfo stores its iterator into that list, giving O(1) removal.
//   * Crossing walks the *opposite* book best-first, matching at the resting
//     (maker) price, generating trades, and consuming levels as they empty.
//
// Everything is single-threaded; the book is not thread-safe by design.
// =============================================================================

#include <cstdint>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace mbo {

// ----------------------------------------------------------------------------
// Numeric aliases. Prices are integers (ticks/cents); never use floating point
// for prices in a matching engine.
// ----------------------------------------------------------------------------
using Price       = std::int64_t;
using Size        = std::int64_t;
using Volume      = std::int64_t;  // px * qty, for VWAP-style aggregates
using ExchOrderID = std::int64_t;

enum class BookSide   { bid, ask };
enum class AggressorSide { buy, sell, none };

// A completed match.
struct Trade {
    ExchOrderID   buy_order_id  = 0;
    ExchOrderID   sell_order_id = 0;
    Price         price         = 0;   // maker (resting) price
    Size          qty           = 0;
    AggressorSide aggressor     = AggressorSide::none;
};

// One resting order.
struct OrderInfo {
    ExchOrderID id   = 0;
    Price       px   = 0;
    Size        qty  = 0;
    BookSide    side = BookSide::bid;
    // Position of this order's id within its Level's FIFO list. Lets us cancel
    // in O(1) without scanning the level.
    std::list<ExchOrderID>::iterator pos{};
};

// One price level: aggregate qty + FIFO order list.
struct Level {
    Price                   px        = 0;
    BookSide                side      = BookSide::bid;
    Size                    total_qty = 0;
    std::list<ExchOrderID>  fifo;      // order ids, oldest at front

    int  num_orders() const { return static_cast<int>(fifo.size()); }
    bool empty()      const { return fifo.empty(); }
};

// Aggregated level view (price + size + order count) used in snapshots.
struct LevelView {
    Price px         = 0;
    Size  qty        = 0;
    int   num_orders = 0;
};

// L1 (top of book) snapshot.
struct L1Snapshot {
    Price bid_px = 0, ask_px = 0;
    Size  bid_qty = 0, ask_qty = 0;
    bool  has_bid = false, has_ask = false;
};

// Result codes for order operations. Callers can branch on these instead of
// the engine aborting (the production original asserted, which is fatal).
enum class OpResult {
    ok,
    rejected_bad_qty,        // qty <= 0
    rejected_duplicate_id,   // add with an id already live
    rejected_unknown_id,     // amend/cancel of an id not in the book
    rejected_self_cross_skip // (reserved) self-trade prevention
};

// ----------------------------------------------------------------------------
// HalfBook: one side of the book (all bids, or all asks).
// ----------------------------------------------------------------------------
class HalfBook {
public:
    explicit HalfBook(BookSide side) : m_side(side) {}

    BookSide side() const { return m_side; }
    bool     empty() const { return m_levels.empty(); }
    std::size_t num_levels() const { return m_levels.size(); }
    std::size_t num_orders() const { return m_total_orders; }

    // Best price level for this side (nullptr if empty).
    const Level* best_level() const;
    // Level at a given price (nullptr if none).
    const Level* level_at(Price px) const;

    // Rest a new order on this side. Assumes id is unique and qty > 0
    // (validated by the owning BookMBO).
    void rest_order(ExchOrderID id, Price px, Size qty);

    // Cancel a resting order. Returns false if the id is not on this side.
    bool cancel(ExchOrderID id);

    // Amend qty in place at the same price. Increasing qty loses time priority
    // (order moves to the back of its level); decreasing keeps it. Returns
    // false if id not found.
    bool amend_qty_same_price(ExchOrderID id, Size new_qty);

    // Match an incoming aggressor against this (opposite) book, best-first.
    // 'aggressor_side' is the side of the incoming order, 'px' its limit.
    // 'qty' is reduced in place by the filled amount. Generated trades are
    // appended to 'out_trades'. Returns total traded volume (px*qty summed).
    Volume cross(BookSide aggressor_side, Price px, Size& qty,
                 ExchOrderID aggressor_id, std::vector<Trade>& out_trades);

    // Snapshot up to 'depth' levels best-first into 'out'.
    void top_levels(int depth, std::vector<LevelView>& out) const;

    const OrderInfo* find(ExchOrderID id) const;

    void clear();

private:
    // Iterator to the best level for this side.
    std::map<Price, Level>::iterator       best_it();
    std::map<Price, Level>::const_iterator best_it() const;

    BookSide                                m_side;
    std::map<Price, Level>                  m_levels;       // keyed by raw px, ascending
    std::unordered_map<ExchOrderID, OrderInfo> m_orders;
    std::size_t                             m_total_orders = 0;
};

// ----------------------------------------------------------------------------
// BookMBO: full order book (both sides) + matching + history + stats.
// ----------------------------------------------------------------------------
class BookMBO {
public:
    BookMBO() = default;

    // ----- order operations -----
    // Add a limit order. It first crosses the opposite book; any residual
    // rests on its own side.
    OpResult add_order(BookSide side, ExchOrderID id, Price px, Size qty);

    // Amend an order. A pure qty change at the same price is handled in place.
    // A price change (or a price-change implied by re-aggression) is treated
    // as cancel + re-add, which re-runs crossing. Returns rejected_unknown_id
    // if the order is not live.
    OpResult amend_order(BookSide side, ExchOrderID id, Price new_px, Size new_qty);

    // Cancel a live order.
    OpResult cancel_order(BookSide side, ExchOrderID id);

    // ----- queries -----
    const HalfBook& bids() const { return m_bid; }
    const HalfBook& asks() const { return m_ask; }

    bool  has_best_bid() const { return !m_bid.empty(); }
    bool  has_best_ask() const { return !m_ask.empty(); }
    Price best_bid() const;          // precondition: has_best_bid()
    Price best_ask() const;          // precondition: has_best_ask()
    Size  best_bid_qty() const;
    Size  best_ask_qty() const;

    // Spread / mid. has_value flags guard the empty-book cases.
    bool   spread(Price& out) const; // best_ask - best_bid
    bool   mid(double& out) const;   // (best_bid + best_ask) / 2.0

    bool  in_cross_state() const;    // best_bid >= best_ask (should be false)

    L1Snapshot l1_snapshot() const;
    // Up to 'depth' levels per side, best-first.
    void lx_snapshot(int depth,
                     std::vector<LevelView>& bids_out,
                     std::vector<LevelView>& asks_out) const;

    const OrderInfo* find_order(ExchOrderID id) const;

    // ----- trade history -----
    const std::vector<Trade>& trades() const { return m_trades; }
    void clear_trades() { m_trades.clear(); }

    // ----- stats -----
    struct Stats {
        std::size_t live_orders     = 0;
        std::size_t bid_levels      = 0;
        std::size_t ask_levels      = 0;
        std::size_t total_trades    = 0;
        Size        total_traded_qty = 0;
    };
    Stats stats() const;

    // ----- utilities -----
    void clear();
    void print() const;  // human-readable book dump

private:
    HalfBook& book(BookSide s)             { return s == BookSide::bid ? m_bid : m_ask; }
    const HalfBook& book(BookSide s) const { return s == BookSide::bid ? m_bid : m_ask; }

    HalfBook m_bid{BookSide::bid};
    HalfBook m_ask{BookSide::ask};
    std::vector<Trade> m_trades;
};

// Convenience for printing.
const char* to_string(BookSide s);
const char* to_string(AggressorSide s);

} // namespace mbo

#endif // MBO_ENGINE_H
