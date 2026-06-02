#ifndef MATCHBOX_TYPES_H
#define MATCHBOX_TYPES_H

// =============================================================================
// MatchBox -- core domain types.
//
// Prices and quantities are integers (ticks / lots). A matching engine must
// never use floating point for price comparison or accumulation.
//
// Timestamps are a logical nanosecond clock owned by the exchange. Using a
// logical clock (rather than wall-clock) is what makes the whole system
// deterministically replayable: feed the same command stream, get the same
// state and the same event stream, byte for byte.
// =============================================================================

#include <cstdint>
#include <string>

namespace mb {

using Price     = std::int64_t;   // in ticks
using Qty       = std::int64_t;   // in lots
using Notional  = std::int64_t;   // price * qty accumulator (VWAP, turnover)
using OrderId   = std::uint64_t;  // exchange-assigned, monotonic
using ClOrdId   = std::uint64_t;  // client order id
using AccountId = std::uint32_t;
using SymbolId  = std::uint32_t;
using Seq       = std::uint64_t;  // global event sequence number
using Ts        = std::int64_t;   // logical nanoseconds

inline constexpr OrderId kNoOrder = 0;
inline constexpr Price   kMarketPx = 0; // sentinel for market orders

enum class Side : std::uint8_t { buy, sell };

inline Side opposite(Side s) { return s == Side::buy ? Side::sell : Side::buy; }
inline const char* to_string(Side s) { return s == Side::buy ? "BUY" : "SELL"; }

// Order types modelled after a real exchange.
enum class OrdType : std::uint8_t {
    limit,        // rest at a price
    market,       // sweep the book, no price protection
    stop,         // becomes a market order when triggered
    stop_limit    // becomes a limit order when triggered
};
const char* to_string(OrdType t);

// Time-in-force.
enum class TIF : std::uint8_t {
    gtc,   // good-till-cancel
    day,   // expires at end of session
    ioc,   // immediate-or-cancel (fill what you can, kill the rest)
    fok    // fill-or-kill (fully fill immediately or reject entirely)
};
const char* to_string(TIF t);

// Self-trade-prevention policy: what to do when an order would match the same
// account's resting order.
enum class STP : std::uint8_t {
    none,            // allow the self-trade (default)
    cancel_resting,  // cancel the resting (maker) order, keep aggressing
    cancel_incoming, // cancel the remainder of the incoming (taker) order
    cancel_both      // cancel both sides' involved quantity
};
const char* to_string(STP p);

// Matching policy per book.
enum class MatchPolicy : std::uint8_t {
    fifo,      // strict price-time priority
    pro_rata   // proportional allocation within a level, time as tiebreak
};
const char* to_string(MatchPolicy p);

// FIX-style order status.
enum class OrdStatus : std::uint8_t {
    new_,
    partially_filled,
    filled,
    canceled,
    replaced,
    rejected,
    expired,
    triggered
};
const char* to_string(OrdStatus s);

// FIX-style execution report type.
enum class ExecType : std::uint8_t {
    accepted,          // order entered the book / acknowledged
    trade,             // a fill occurred
    canceled,
    replaced,
    rejected,
    expired,
    triggered,         // a stop order activated
    stp_canceled       // canceled by self-trade prevention
};
const char* to_string(ExecType e);

// An execution report -- the universal output of the engine. Every state
// transition of every order emits one or more of these. Mirrors FIX 8.x.
struct ExecReport {
    ExecType  exec_type = ExecType::accepted;
    OrdStatus status    = OrdStatus::new_;

    SymbolId  symbol     = 0;
    OrderId   order_id   = kNoOrder;
    ClOrdId   cl_ord_id  = 0;
    AccountId account    = 0;
    Side      side       = Side::buy;

    Price     order_px   = 0;   // limit price of the order
    Qty       order_qty  = 0;   // original quantity

    // Trade-specific (exec_type == trade):
    Price     last_px    = 0;   // fill price
    Qty       last_qty   = 0;   // fill quantity
    OrderId   contra     = kNoOrder; // the other side's order id

    Qty       cum_qty    = 0;   // total filled so far
    Qty       leaves_qty = 0;   // remaining open quantity

    Ts        ts         = 0;
    Seq       seq        = 0;
    std::string text;           // human-readable reason (rejects etc.)
};

// A public trade print (anonymised, for the market-data tape).
struct TradePrint {
    SymbolId symbol    = 0;
    Price    price     = 0;
    Qty      qty       = 0;
    Side     aggressor = Side::buy; // side that crossed the spread
    Ts       ts        = 0;
    Seq      seq       = 0;
};

} // namespace mb

#endif // MATCHBOX_TYPES_H
