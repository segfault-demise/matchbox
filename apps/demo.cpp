// =============================================================================
// MatchBox guided demo. Walks through the engine's features with annotated
// output -- the script to run when presenting the project.
// =============================================================================

#include "matchbox/exchange.h"
#include "util.h"
#include <cstdio>

using namespace mb;

static SymbolId SYM = 1;

int main() {
    std::printf("\033[1mMatchBox -- mini exchange demo\033[0m\n");

    Exchange ex(true);
    SymbolConfig cfg; cfg.id = SYM; cfg.name = "ACME"; cfg.policy = MatchPolicy::fifo;
    cfg.candle_interval_ns = 1'000'000'000;
    ex.define_symbol(cfg);

    // ---------------------------------------------------------------
    print_rule("1. Build a resting book (price-time priority)");
    ex.submit(SYM, 10, Side::buy,  OrdType::limit, TIF::gtc,  99, 100);
    ex.submit(SYM, 11, Side::buy,  OrdType::limit, TIF::gtc, 100, 200);
    ex.submit(SYM, 12, Side::buy,  OrdType::limit, TIF::gtc, 100, 150); // behind @100
    ex.submit(SYM, 13, Side::sell, OrdType::limit, TIF::gtc, 102, 120);
    ex.submit(SYM, 14, Side::sell, OrdType::limit, TIF::gtc, 103, 300);
    print_l2(ex.book(SYM));

    // ---------------------------------------------------------------
    print_rule("2. Aggressive sell sweeps the bid (trades at maker prices)");
    {
        std::size_t rf = ex.reports().size();
        ex.submit(SYM, 20, Side::sell, OrdType::limit, TIF::gtc, 100, 260);
        print_reports(ex.reports(), rf);
        print_l2(ex.book(SYM));
    }

    // ---------------------------------------------------------------
    print_rule("3. IOC, FOK and post-only");
    {
        std::size_t rf = ex.reports().size();
        std::printf("  IOC buy 500 @101 (only 102+ available -> nothing, killed):\n");
        ex.submit(SYM, 30, Side::buy, OrdType::limit, TIF::ioc, 101, 500);
        std::printf("  FOK buy 1000 @103 (not enough -> rejected):\n");
        ex.submit(SYM, 31, Side::buy, OrdType::limit, TIF::fok, 103, 1000);
        std::printf("  post-only buy @102 (would cross -> rejected):\n");
        ex.submit(SYM, 32, Side::buy, OrdType::limit, TIF::gtc, 102, 10, 0, /*post_only*/true);
        print_reports(ex.reports(), rf);
    }

    // ---------------------------------------------------------------
    print_rule("4. Self-trade prevention (same account)");
    {
        Exchange e2(false);
        SymbolConfig c2; c2.id=SYM; c2.name="STP"; e2.define_symbol(c2);
        e2.submit(SYM, 7, Side::sell, OrdType::limit, TIF::gtc, 100, 50);
        std::size_t rf = e2.reports().size();
        std::printf("  acct 7 sends a buy that would hit its own resting sell (cancel_resting):\n");
        e2.submit(SYM, 7, Side::buy, OrdType::limit, TIF::gtc, 100, 50, 0, false, STP::cancel_resting);
        print_reports(e2.reports(), rf);
    }

    // ---------------------------------------------------------------
    print_rule("5. Stop order triggering");
    {
        Exchange e3(false);
        SymbolConfig c3; c3.id=SYM; c3.name="STOP"; e3.define_symbol(c3);
        e3.submit(SYM, 1, Side::sell, OrdType::limit, TIF::gtc, 110, 500); // liquidity
        e3.submit(SYM, 2, Side::buy,  OrdType::limit, TIF::gtc, 100, 50);
        std::printf("  resting buy STOP @105, qty 80 (activates when last >= 105)\n");
        e3.submit(SYM, 3, Side::buy, OrdType::stop, TIF::gtc, 0, 80, /*stop_px*/105);
        std::size_t rf = e3.reports().size();
        std::printf("  a trade prints at 110 -> stop triggers into a market buy:\n");
        e3.submit(SYM, 4, Side::buy, OrdType::limit, TIF::gtc, 110, 10);
        print_reports(e3.reports(), rf);
    }

    // ---------------------------------------------------------------
    print_rule("6. Pre-trade risk controls");
    {
        Exchange e4(false);
        SymbolConfig c4; c4.id=SYM; c4.name="RISK"; e4.define_symbol(c4);
        RiskLimits L; L.max_order_qty=1000; L.max_order_notional=500000; L.max_position=2000;
        e4.set_risk(42, L);
        std::size_t rf = e4.reports().size();
        std::printf("  acct 42 limits: max_qty=1000 max_notional=500000 max_pos=2000\n");
        e4.submit(SYM, 42, Side::buy, OrdType::limit, TIF::gtc, 100, 5000);   // qty
        e4.submit(SYM, 42, Side::buy, OrdType::limit, TIF::gtc, 1000, 800);   // notional
        print_reports(e4.reports(), rf);
    }

    // ---------------------------------------------------------------
    print_rule("7. Positions & P&L");
    {
        Exchange e5(false);
        SymbolConfig c5; c5.id=SYM; c5.name="PNL"; e5.define_symbol(c5);
        e5.submit(SYM, 3, Side::sell, OrdType::limit, TIF::gtc, 100, 100);
        e5.submit(SYM, 2, Side::buy,  OrdType::limit, TIF::gtc, 100, 100); // acct2 long 100@100
        e5.submit(SYM, 4, Side::buy,  OrdType::limit, TIF::gtc, 105, 100);
        e5.submit(SYM, 2, Side::sell, OrdType::limit, TIF::gtc, 105, 100); // acct2 flat, +5/sh
        const Position* p = e5.accounts().get(2, SYM);
        std::printf("  acct 2: pos=%lld  realized P&L=%lld (bought %lld @100, sold %lld @105)\n",
            (long long)p->qty, (long long)p->realized, (long long)p->bought, (long long)p->sold);
    }

    // ---------------------------------------------------------------
    print_rule("8. Deterministic journal + replay");
    std::printf("  this session journaled %zu commands.\n", ex.journal().size());
    {
        Exchange rep(false);
        rep.replay(ex.journal());
        bool match = (rep.reports().size() == ex.reports().size());
        std::printf("  replayed into a fresh exchange -> %zu events (%s original)\n",
            rep.reports().size(), match ? "matches" : "DIFFERS FROM");
    }

    std::printf("\nDone. See `sim` for a live market simulation with latency stats.\n");
    return 0;
}
