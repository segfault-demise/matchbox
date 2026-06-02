#ifndef MATCHBOX_EXCHANGE_H
#define MATCHBOX_EXCHANGE_H

// =============================================================================
// Exchange: the orchestrator.
//
// Owns the symbol books, the shared sequencer/clock, the risk engine, the
// market-data aggregators, the account/position book, latency metrics, and the
// journal. A client command flows:
//
//   command -> [journal] -> [risk] -> [book match] -> [accounts + market data]
//                                          |
//                                          +-> ExecReports + TradePrints
//
// Order ids are assigned here, monotonically, so a replayed command stream
// reproduces identical ids and identical output.
// =============================================================================

#include "matchbox/accounts.h"
#include "matchbox/journal.h"
#include "matchbox/market_data.h"
#include "matchbox/metrics.h"
#include "matchbox/order_book.h"
#include "matchbox/risk.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace mb {

struct SymbolConfig {
    SymbolId    id;
    std::string name;
    MatchPolicy policy = MatchPolicy::fifo;
    Ts          candle_interval_ns = 1'000'000'000;
};

class Exchange {
public:
    explicit Exchange(bool enable_journal = true) : m_journal_on(enable_journal) {}

    // ----- configuration -----
    void define_symbol(const SymbolConfig& cfg);
    void set_risk(AccountId acct, const RiskLimits& lim);

    // ----- clock -----
    void advance_time(Ts dt) {
        m_seq.advance(dt);
        if (m_journal_on) { Command c; c.kind = Command::Kind::advance; c.dt = dt; m_journal.append(c); }
    }
    Ts now() const { return m_seq.now(); }

    // ----- client API (returns the exchange order id, or kNoOrder on reject) -----
    // For a new order the engine assigns the OrderId. cl is the client's id.
    OrderId submit(SymbolId sym, AccountId acct, Side side, OrdType type, TIF tif,
                   Price px, Qty qty, Price stop_px = 0, bool post_only = false,
                   STP stp = STP::none, ClOrdId cl = 0);

    bool cancel(SymbolId sym, AccountId acct, OrderId order_id);
    bool amend(SymbolId sym, AccountId acct, OrderId order_id, Price px, Qty qty);

    // end-of-session housekeeping (expire DAY orders)
    void end_session();

    // ----- replay -----
    // Apply a journal of commands to THIS (fresh) exchange.
    void replay(const Journal& j);

    // ----- accessors -----
    const OrderBook&  book(SymbolId s) const { return *m_books.at(s).book; }
    const MarketData& md(SymbolId s)   const { return m_books.at(s).md; }
    const Accounts&   accounts() const { return m_accounts; }
    const Journal&    journal() const  { return m_journal; }
    const LatencyHistogram& latency() const { return m_lat; }
    Sequencer& sequencer() { return m_seq; }

    // All exec reports / trade prints produced since construction.
    const std::vector<ExecReport>& reports() const { return m_reports; }
    const std::vector<TradePrint>& tape()    const { return m_tape; }

    SymbolId symbol_id(const std::string& name) const;
    const std::string& symbol_name(SymbolId s) const { return m_books.at(s).cfg.name; }
    std::vector<SymbolId> symbols() const;

private:
    struct SymBook {
        SymbolConfig cfg;
        std::unique_ptr<OrderBook> book;
        MarketData md;
        SymBook(Ts iv) : md(iv) {}
    };

    // Push new exec reports/prints through accounts + market data.
    void post_process(std::size_t report_from, std::size_t tape_from, SymbolId sym);

    Sequencer m_seq;
    std::unordered_map<SymbolId, SymBook> m_books;
    std::unordered_map<std::string, SymbolId> m_by_name;
    RiskEngine m_risk;
    Accounts   m_accounts;
    Journal    m_journal;
    LatencyHistogram m_lat;

    std::vector<ExecReport> m_reports;
    std::vector<TradePrint> m_tape;

    OrderId m_next_order_id = 1;
    bool    m_journal_on;
};

} // namespace mb

#endif // MATCHBOX_EXCHANGE_H
