// =============================================================================
// MatchBox test suite. Tiny assertion framework + thorough coverage of the
// matching invariants, order types, risk, accounting, market data, and the
// journal-replay determinism guarantee.
// =============================================================================

#include "matchbox/exchange.h"
#include "matchbox/simulator.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

using namespace mb;

// ----- micro test framework --------------------------------------------------
static int g_checks = 0, g_fails = 0;
static std::string g_cur;
#define CHECK(cond) do { ++g_checks; if(!(cond)){ ++g_fails; \
    std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__, #cond);} } while(0)
#define CHECK_EQ(a,b) do { ++g_checks; auto _a=(a); auto _b=(b); if(!(_a==_b)){ ++g_fails; \
    std::printf("  [FAIL] %s:%d  %s == %s  (got %lld vs %lld)\n", __FILE__, __LINE__, #a, #b, \
    (long long)_a,(long long)_b);} } while(0)

struct Test { const char* name; std::function<void()> fn; };
static std::vector<Test>& tests() { static std::vector<Test> t; return t; }
#define TEST(name) static void name(); \
    static int reg_##name = (tests().push_back({#name, name}), 0); \
    static void name()

// ----- helpers ---------------------------------------------------------------
struct Book {
    Sequencer seq;
    std::vector<ExecReport> rpt;
    std::vector<TradePrint> tape;
    OrderBook ob;
    Book(MatchPolicy p = MatchPolicy::fifo) : ob(1, seq, rpt, tape, p) {}
};

static NewOrder lim(OrderId id, Side s, Price px, Qty q, TIF tif = TIF::gtc,
                    AccountId a = 1) {
    NewOrder o; o.id=id; o.account=a; o.side=s; o.type=OrdType::limit; o.tif=tif;
    o.px=px; o.qty=q; return o;
}
static int count_trades(const std::vector<TradePrint>& tp, size_t from=0){ return (int)(tp.size()-from);}

// =============================================================================
// FIFO / price-time
// =============================================================================
TEST(fifo_within_level) {
    Book b;
    b.ob.submit(lim(1, Side::buy, 100, 10));
    b.ob.submit(lim(2, Side::buy, 100, 10));      // behind #1
    size_t tf = b.tape.size();
    b.ob.submit(lim(3, Side::sell, 100, 10));      // crosses 10 -> hits #1 only
    CHECK_EQ(count_trades(b.tape, tf), 1);
    CHECK(b.ob.find(1) == nullptr);               // #1 filled first (FIFO)
    CHECK(b.ob.find(2) != nullptr);
    CHECK_EQ(b.ob.find(2)->leaves, 10);
}

TEST(price_priority_across_levels) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 105, 10));
    b.ob.submit(lim(2, Side::sell, 104, 10));      // better ask
    size_t tf = b.tape.size();
    b.ob.submit(lim(3, Side::buy, 110, 10));      // should hit 104 first
    CHECK_EQ(b.tape[tf].price, 104);
}

TEST(trade_at_maker_price) {
    Book b;
    b.ob.submit(lim(1, Side::buy, 105, 100));     // resting buy
    size_t tf = b.tape.size();
    b.ob.submit(lim(2, Side::sell, 104, 60));      // aggressive sell @104
    CHECK_EQ(b.tape[tf].price, 105);              // executes at maker 105
    CHECK_EQ(b.tape[tf].qty, 60);
    CHECK_EQ(b.ob.find(1)->leaves, 40);
    CHECK(b.ob.find(2) == nullptr);
}

TEST(multi_level_sweep) {
    Book b;
    b.ob.submit(lim(1, Side::buy, 105, 100));
    b.ob.submit(lim(2, Side::buy, 104, 100));
    b.ob.submit(lim(3, Side::buy, 103, 100));
    size_t tf = b.tape.size();
    b.ob.submit(lim(9, Side::sell, 102, 250));
    CHECK_EQ(count_trades(b.tape, tf), 3);
    CHECK_EQ(b.tape[tf+0].price, 105);
    CHECK_EQ(b.tape[tf+1].price, 104);
    CHECK_EQ(b.tape[tf+2].price, 103);
    CHECK_EQ(b.tape[tf+2].qty, 50);               // 250-200 left
    CHECK_EQ(b.ob.find(3)->leaves, 50);
    CHECK(!b.ob.has_bid()==false);                // bid 103 remains
    CHECK_EQ(b.ob.best_bid(), 103);
}

// =============================================================================
// order types / TIF
// =============================================================================
TEST(market_order_sweeps_and_cancels_remainder) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 30));
    NewOrder m; m.id=2; m.account=1; m.side=Side::buy; m.type=OrdType::market; m.tif=TIF::ioc; m.qty=50;
    size_t tf=b.tape.size();
    b.ob.submit(m);
    CHECK_EQ(count_trades(b.tape, tf), 1);
    CHECK_EQ(b.tape[tf].qty, 30);
    CHECK(b.ob.find(2)==nullptr);                 // remainder not rested
    CHECK(!b.ob.has_ask());
}

TEST(ioc_fills_then_cancels) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 30));
    b.ob.submit(lim(2, Side::buy, 100, 50, TIF::ioc));
    CHECK(b.ob.find(2)==nullptr);                 // 30 filled, 20 canceled, not rested
    CHECK(!b.ob.has_bid());
}

TEST(fok_all_or_nothing) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 30));
    size_t tf=b.tape.size();
    b.ob.submit(lim(2, Side::buy, 100, 50, TIF::fok));   // needs 50, only 30 -> reject
    CHECK_EQ(count_trades(b.tape, tf), 0);
    CHECK(b.ob.find(1)!=nullptr);                 // resting ask untouched
    b.ob.submit(lim(3, Side::buy, 100, 30, TIF::fok));   // exactly fillable
    CHECK_EQ(count_trades(b.tape, tf), 1);
}

TEST(post_only_rejects_when_crossing) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 10));
    NewOrder po = lim(2, Side::buy, 100, 10); po.post_only=true;  // would cross
    size_t tf=b.tape.size();
    b.ob.submit(po);
    CHECK_EQ(count_trades(b.tape, tf), 0);
    CHECK(b.ob.find(2)==nullptr);
    NewOrder po2 = lim(3, Side::buy, 99, 10); po2.post_only=true; // rests, no cross
    b.ob.submit(po2);
    CHECK(b.ob.find(3)!=nullptr);
}

// =============================================================================
// self-trade prevention
// =============================================================================
TEST(stp_cancel_resting) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 10, TIF::gtc, /*acct*/7));
    NewOrder t = lim(2, Side::buy, 100, 10, TIF::gtc, /*acct*/7); t.stp=STP::cancel_resting;
    size_t tf=b.tape.size();
    b.ob.submit(t);
    CHECK_EQ(count_trades(b.tape, tf), 0);        // no self trade
    CHECK(b.ob.find(1)==nullptr);                 // resting canceled
    CHECK(b.ob.find(2)!=nullptr);                 // incoming rests (no other liquidity)
}

TEST(stp_cancel_incoming) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 10, TIF::gtc, 7));
    NewOrder t = lim(2, Side::buy, 100, 10, TIF::gtc, 7); t.stp=STP::cancel_incoming;
    size_t tf=b.tape.size();
    b.ob.submit(t);
    CHECK_EQ(count_trades(b.tape, tf), 0);
    CHECK(b.ob.find(1)!=nullptr);                 // resting kept
    CHECK(b.ob.find(2)==nullptr);                 // incoming killed
}

TEST(stp_cancel_both) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 10, TIF::gtc, 7));
    NewOrder t = lim(2, Side::buy, 100, 6, TIF::gtc, 7); t.stp=STP::cancel_both;
    size_t tf=b.tape.size();
    b.ob.submit(t);
    CHECK_EQ(count_trades(b.tape, tf), 0);
    CHECK_EQ(b.ob.find(1)->leaves, 4);            // 6 decremented from 10
    CHECK(b.ob.find(2)==nullptr);                 // incoming fully consumed by STP
}

TEST(stp_allows_when_different_accounts) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 100, 10, TIF::gtc, /*acct*/7));
    NewOrder t = lim(2, Side::buy, 100, 10, TIF::gtc, /*acct*/8); t.stp=STP::cancel_resting;
    size_t tf=b.tape.size();
    b.ob.submit(t);
    CHECK_EQ(count_trades(b.tape, tf), 1);        // different accounts -> normal trade
}

// =============================================================================
// stops
// =============================================================================
TEST(stop_triggers_on_trade) {
    Book b;
    // resting liquidity for the triggered stop to hit
    b.ob.submit(lim(1, Side::sell, 110, 100));
    b.ob.submit(lim(2, Side::buy, 100, 10));
    // buy stop @105: triggers when last trade >= 105
    NewOrder st; st.id=3; st.account=2; st.side=Side::buy; st.type=OrdType::stop;
    st.tif=TIF::gtc; st.stop_px=105; st.qty=20;
    b.ob.submit(st);
    CHECK_EQ(b.ob.num_pending_stops(), 1u);
    // cause a trade at 110 (>=105) -> stop triggers, becomes market buy, hits ask 110
    size_t tf=b.tape.size();
    b.ob.submit(lim(4, Side::buy, 110, 10));      // trades vs ask 110 -> last=110
    CHECK_EQ(b.ob.num_pending_stops(), 0u);       // stop fired
    CHECK(count_trades(b.tape, tf) >= 2);         // the inducing trade + stop fill(s)
}

TEST(stop_limit_becomes_limit) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 110, 100));
    NewOrder st; st.id=3; st.account=2; st.side=Side::buy; st.type=OrdType::stop_limit;
    st.tif=TIF::gtc; st.stop_px=105; st.px=108; st.qty=20;   // limit 108 < ask 110
    b.ob.submit(st);
    b.ob.submit(lim(4, Side::buy, 110, 10));      // trade @110 triggers stop-limit
    // stop-limit @108 cannot hit ask@110 -> rests as a bid at 108
    CHECK(b.ob.has_bid());
    CHECK_EQ(b.ob.best_bid(), 108);
}

// =============================================================================
// amend / cancel
// =============================================================================
TEST(amend_qty_down_keeps_priority) {
    Book b;
    b.ob.submit(lim(1, Side::buy, 100, 10));
    b.ob.submit(lim(2, Side::buy, 100, 10));
    b.ob.amend(1, 1, 100, 5);                     // reduce -> keeps front
    size_t tf=b.tape.size();
    b.ob.submit(lim(3, Side::sell, 100, 5));       // should hit #1 (still first)
    CHECK_EQ(b.tape[tf].qty, 5);
    CHECK(b.ob.find(1)==nullptr);
    CHECK_EQ(b.ob.find(2)->leaves, 10);
}

TEST(amend_qty_up_loses_priority) {
    Book b;
    b.ob.submit(lim(1, Side::buy, 100, 10));
    b.ob.submit(lim(2, Side::buy, 100, 10));
    b.ob.amend(1, 1, 100, 20);                    // increase -> to back
    size_t tf=b.tape.size();
    b.ob.submit(lim(3, Side::sell, 100, 10));      // should now hit #2
    (void)tf;
    CHECK(b.ob.find(2)==nullptr);
    CHECK(b.ob.find(1)!=nullptr);
    CHECK_EQ(b.ob.find(1)->leaves, 20);
}

TEST(amend_price_recrosses) {
    Book b;
    b.ob.submit(lim(1, Side::sell, 105, 10));
    b.ob.submit(lim(2, Side::buy, 100, 10));      // resting bid, no cross
    size_t tf=b.tape.size();
    b.ob.amend(2, 1, 106, 10);                    // reprice bid up to 106 -> crosses ask 105
    CHECK_EQ(count_trades(b.tape, tf), 1);
    CHECK_EQ(b.tape[tf].price, 105);
}

TEST(cancel_semantics) {
    Book b;
    b.ob.submit(lim(1, Side::buy, 100, 10, TIF::gtc, /*acct*/3));
    CHECK(b.ob.cancel(999, 3) == false);          // unknown
    CHECK(b.ob.cancel(1, 4) == false);            // wrong account
    CHECK(b.ob.cancel(1, 3) == true);             // ok
    CHECK(b.ob.find(1)==nullptr);
}

TEST(reject_bad_and_duplicate) {
    Book b;
    size_t rf=b.rpt.size();
    b.ob.submit(lim(1, Side::buy, 100, 0));       // zero qty
    CHECK(b.rpt[rf].exec_type==ExecType::rejected);
    b.ob.submit(lim(2, Side::buy, 100, 10));
    rf=b.rpt.size();
    b.ob.submit(lim(2, Side::buy, 100, 10));      // duplicate id
    CHECK(b.rpt[rf].exec_type==ExecType::rejected);
}

// =============================================================================
// pro-rata
// =============================================================================
TEST(pro_rata_proportional) {
    Book b(MatchPolicy::pro_rata);
    b.ob.submit(lim(1, Side::sell, 100, 30));      // 75% of level
    b.ob.submit(lim(2, Side::sell, 100, 10));      // 25% of level
    b.ob.submit(lim(3, Side::buy, 100, 20));      // take 20 from 40
    // proportional: #1 ~ 15, #2 ~ 5 (floor + remainder by time)
    CHECK_EQ(b.ob.find(1)->leaves, 30 - 15);
    CHECK_EQ(b.ob.find(2)->leaves, 10 - 5);
}

// =============================================================================
// risk
// =============================================================================
TEST(risk_checks) {
    Exchange ex(false);
    SymbolConfig cfg; cfg.id=1; cfg.name="AAA"; ex.define_symbol(cfg);
    RiskLimits L; L.max_order_qty=100; L.max_order_notional=100000; L.max_position=150; L.price_band_bps=500;
    ex.set_risk(2, L);
    // qty
    CHECK(ex.submit(1,2,Side::buy,OrdType::limit,TIF::gtc,100,200)==kNoOrder);
    // notional (px*qty)
    CHECK(ex.submit(1,2,Side::buy,OrdType::limit,TIF::gtc,2000,80)==kNoOrder); // 160000>100000
    // ok order
    OrderId ok = ex.submit(1,2,Side::buy,OrdType::limit,TIF::gtc,100,50);
    CHECK(ok!=kNoOrder);
    // position: already +50, add 120 -> 170 > 150
    CHECK(ex.submit(1,2,Side::buy,OrdType::limit,TIF::gtc,100,120)==kNoOrder);
}

// =============================================================================
// accounts / pnl
// =============================================================================
TEST(pnl_long_then_sell) {
    Exchange ex(false);
    SymbolConfig cfg; cfg.id=1; cfg.name="AAA"; ex.define_symbol(cfg);
    // acct 2 buys 10 @100 from acct 3
    ex.submit(1,3,Side::sell,OrdType::limit,TIF::gtc,100,10);
    ex.submit(1,2,Side::buy, OrdType::limit,TIF::gtc,100,10);
    const Position* p = ex.accounts().get(2,1);
    CHECK(p!=nullptr); CHECK_EQ(p->qty,10); CHECK_EQ((long long)p->avg_px,100);
    // acct 2 sells 10 @110 to acct 4 -> realize +100
    ex.submit(1,4,Side::buy, OrdType::limit,TIF::gtc,110,10);
    ex.submit(1,2,Side::sell,OrdType::limit,TIF::gtc,110,10);
    p = ex.accounts().get(2,1);
    CHECK_EQ(p->qty,0);
    CHECK_EQ((long long)p->realized, 100);
}

// =============================================================================
// market data
// =============================================================================
TEST(market_data_vwap_candles) {
    Exchange ex(false);
    SymbolConfig cfg; cfg.id=1; cfg.name="AAA"; cfg.candle_interval_ns=1000; ex.define_symbol(cfg);
    ex.submit(1,3,Side::sell,OrdType::limit,TIF::gtc,100,10);
    ex.submit(1,2,Side::buy ,OrdType::limit,TIF::gtc,100,10);  // trade 10@100
    ex.advance_time(2000);
    ex.submit(1,3,Side::sell,OrdType::limit,TIF::gtc,102,10);
    ex.submit(1,2,Side::buy ,OrdType::limit,TIF::gtc,102,10);  // trade 10@102
    const MarketData& md = ex.md(1);
    CHECK_EQ(md.volume(), 20);
    CHECK_EQ((long long)(md.vwap()*100), (long long)((100*10+102*10)/20.0*100));
    CHECK(md.candles().size() >= 2u);
    CHECK_EQ(md.high(), 102);
    CHECK_EQ(md.low(), 100);
}

// =============================================================================
// journal replay determinism
// =============================================================================
static std::string fingerprint(const std::vector<ExecReport>& rs) {
    std::string s; s.reserve(rs.size()*8);
    for (const auto& r : rs) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%d|%llu|%lld|%lld|%lld;",
            (int)r.exec_type, (unsigned long long)r.order_id,
            (long long)r.last_px, (long long)r.last_qty, (long long)r.leaves_qty);
        s += buf;
    }
    return s;
}

TEST(replay_is_deterministic) {
    // run a simulation with journaling
    Exchange a(true);
    SymbolConfig cfg; cfg.id=1; cfg.name="SIM"; cfg.policy=MatchPolicy::fifo;
    a.define_symbol(cfg);
    SimConfig sc; sc.sym=1; sc.seed=999;
    MarketSimulator sim(a, sc);
    sim.run(500);
    a.end_session();

    // replay the journal into a fresh exchange
    Exchange b(false);
    b.replay(a.journal());

    CHECK_EQ(a.reports().size(), b.reports().size());
    CHECK(fingerprint(a.reports()) == fingerprint(b.reports()));
    // final L1 must match
    CHECK_EQ(a.book(1).has_bid(), b.book(1).has_bid());
    if (a.book(1).has_bid() && b.book(1).has_bid())
        CHECK_EQ(a.book(1).best_bid(), b.book(1).best_bid());
    CHECK_EQ((long long)a.md(1).volume(), (long long)b.md(1).volume());
}

TEST(journal_file_roundtrip) {
    Exchange a(true);
    SymbolConfig cfg; cfg.id=1; cfg.name="SIM"; a.define_symbol(cfg);
    SimConfig sc; sc.sym=1; sc.seed=7; MarketSimulator sim(a, sc); sim.run(200); a.end_session();
    CHECK(a.journal().save("mb_journal.txt"));
    Journal j; CHECK(j.load("/tmp/mb_journal.txt"));
    Exchange c(false); c.replay(j);
    CHECK_EQ(a.reports().size(), c.reports().size());
    CHECK(fingerprint(a.reports()) == fingerprint(c.reports()));
}

// =============================================================================
int main() {
    std::printf("Running %zu test groups...\n\n", tests().size());
    for (auto& t : tests()) {
        g_cur = t.name;
        int before = g_fails;
        t.fn();
        std::printf("  %-42s %s\n", t.name, (g_fails==before) ? "ok" : "FAILED");
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
