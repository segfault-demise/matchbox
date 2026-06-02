// =============================================================================
// main.cpp -- Standalone demonstration of the MBO order book engine.
//
// Build:   g++ -std=c++17 -O2 -Wall -Wextra mbo.cpp main.cpp -o mbo_demo
// Run:     ./mbo_demo
// =============================================================================

#include "mbo.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

using namespace mbo;

// --- small printing helpers --------------------------------------------------

static void banner(const char* title) {
    std::cout << "\n";
    std::cout << "============================================================\n";
    std::cout << " " << title << "\n";
    std::cout << "============================================================\n";
}

static const char* res_str(OpResult r) {
    switch (r) {
        case OpResult::ok:                     return "ok";
        case OpResult::rejected_bad_qty:       return "REJECTED (bad qty)";
        case OpResult::rejected_duplicate_id:  return "REJECTED (duplicate id)";
        case OpResult::rejected_unknown_id:    return "REJECTED (unknown id)";
        case OpResult::rejected_self_cross_skip:return "REJECTED (self-cross)";
    }
    return "?";
}

static void print_l1(const BookMBO& book) {
    L1Snapshot s = book.l1_snapshot();
    std::cout << "  L1: bid ";
    if (s.has_bid) std::cout << s.bid_qty << " @ " << s.bid_px; else std::cout << "  --  ";
    std::cout << "   |   ask ";
    if (s.has_ask) std::cout << s.ask_qty << " @ " << s.ask_px; else std::cout << "  --  ";
    Price sp; double m;
    if (book.spread(sp)) std::cout << "   spread=" << sp;
    if (book.mid(m))     std::cout << "   mid=" << m;
    std::cout << "\n";
}

static void print_trades(const BookMBO& book, std::size_t from) {
    const auto& tr = book.trades();
    if (from >= tr.size()) { std::cout << "  (no trades)\n"; return; }
    for (std::size_t i = from; i < tr.size(); ++i) {
        const Trade& t = tr[i];
        std::cout << "  TRADE  buy#" << t.buy_order_id
                  << " sell#" << t.sell_order_id
                  << "  " << t.qty << " @ " << t.price
                  << "  (aggressor " << to_string(t.aggressor) << ")\n";
    }
}

// =============================================================================

static void scenario_1_basic_insertion() {
    banner("Scenario 1 - Basic order insertion");
    BookMBO book;
    book.add_order(BookSide::bid, 1, 100, 10);
    book.add_order(BookSide::bid, 2,  99, 20);
    book.add_order(BookSide::bid, 3,  98, 30);
    book.add_order(BookSide::ask, 4, 103, 15);
    book.add_order(BookSide::ask, 5, 104, 25);
    book.add_order(BookSide::ask, 6, 105, 35);
    book.print();
    print_l1(book);
}

static void scenario_2_level_aggregation() {
    banner("Scenario 2 - Price level aggregation (multiple orders, one level)");
    BookMBO book;
    book.add_order(BookSide::bid, 10, 100, 10);
    book.add_order(BookSide::bid, 11, 100, 25);  // same price
    book.add_order(BookSide::bid, 12, 100,  5);  // same price
    book.add_order(BookSide::ask, 20, 105, 40);

    const Level* lvl = book.bids().best_level();
    std::cout << "  Bid level @ " << lvl->px
              << ":  total qty = " << lvl->total_qty
              << ",  #orders = " << lvl->num_orders() << "\n";
    std::cout << "  FIFO order of ids at that level: ";
    for (ExchOrderID id : lvl->fifo) std::cout << id << " ";
    std::cout << "\n";
    book.print();
}

static void scenario_3_amendment() {
    banner("Scenario 3 - Order amendment");
    BookMBO book;
    book.add_order(BookSide::bid, 1, 100, 10);
    book.add_order(BookSide::bid, 2, 100, 20);  // behind order 1 in FIFO
    book.add_order(BookSide::ask, 9, 110, 50);

    auto show = [&](const char* what) {
        const Level* l = book.bids().best_level();
        std::cout << "  after " << what << ": level @ " << l->px
                  << " total=" << l->total_qty << " #ord=" << l->num_orders()
                  << "  FIFO: ";
        for (ExchOrderID id : l->fifo) std::cout << id << " ";
        std::cout << "\n";
    };
    show("initial (FIFO 1,2)");

    book.amend_order(BookSide::bid, 1, 100, 30);  // qty UP, same price -> loses priority
    show("amend #1 qty 10->30 (loses time priority, moves behind #2)");

    book.amend_order(BookSide::bid, 2, 100, 5);   // qty DOWN -> keeps priority
    show("amend #2 qty 20->5 (keeps priority)");

    book.amend_order(BookSide::bid, 1, 101, 30);  // price change -> repriced level
    std::cout << "  after amend #1 price 100->101 (new best bid level):\n";
    book.print();
}

static void scenario_4_cancellation() {
    banner("Scenario 4 - Order cancellation & level removal");
    BookMBO book;
    book.add_order(BookSide::ask, 1, 105, 10);
    book.add_order(BookSide::ask, 2, 105, 20);  // same level as #1
    book.add_order(BookSide::ask, 3, 106, 30);  // lone order on its level
    book.print();

    std::cout << "  cancel #1 (level 105 still has #2): "
              << res_str(book.cancel_order(BookSide::ask, 1)) << "\n";
    const Level* l = book.asks().level_at(105);
    std::cout << "  level 105 -> total=" << l->total_qty << " #ord=" << l->num_orders() << "\n";

    std::cout << "  cancel #3 (last order on level 106 -> level removed): "
              << res_str(book.cancel_order(BookSide::ask, 3)) << "\n";
    std::cout << "  level 106 present? "
              << (book.asks().level_at(106) ? "yes" : "no (removed)") << "\n";
    book.print();
}

static void scenario_5_crossing_trade() {
    banner("Scenario 5 - Crossing trade");
    BookMBO book;
    // Resting BUY 100 @ 105.
    book.add_order(BookSide::bid, 1, 105, 100);
    std::cout << "  rested BUY 100 @ 105\n";
    book.print();

    // Aggressive SELL 60 @ 104 -> crosses the bid at maker price 105.
    std::size_t before = book.trades().size();
    std::cout << "\n  incoming SELL 60 @ 104:\n";
    book.add_order(BookSide::ask, 2, 104, 60);
    print_trades(book, before);

    const OrderInfo* rest = book.find_order(1);
    std::cout << "  remaining on buy #1: " << (rest ? rest->qty : 0) << " (was 100)\n";
    std::cout << "  sell #2 fully filled? " << (book.find_order(2) ? "no" : "yes") << "\n";
    book.print();
    print_l1(book);
}

static void scenario_6_multi_level_sweep() {
    banner("Scenario 6 - Multi-level sweep");
    BookMBO book;
    book.add_order(BookSide::bid, 1, 105, 100);
    book.add_order(BookSide::bid, 2, 104, 100);
    book.add_order(BookSide::bid, 3, 103, 100);
    std::cout << "  resting bids: 100@105, 100@104, 100@103\n";
    book.print();

    std::cout << "\n  incoming SELL 250 @ 102 (sweeps 105, 104, partial 103):\n";
    std::size_t before = book.trades().size();
    book.add_order(BookSide::ask, 9, 102, 250);
    print_trades(book, before);

    std::cout << "  levels consumed: 105 gone? " << (book.bids().level_at(105) ? "no" : "yes")
              << ", 104 gone? " << (book.bids().level_at(104) ? "no" : "yes") << "\n";
    const Level* l103 = book.bids().level_at(103);
    std::cout << "  level 103 remaining qty: " << (l103 ? l103->total_qty : 0) << " (250-200=50 consumed)\n";
    book.print();
}

static void scenario_7_snapshots() {
    banner("Scenario 7 - Snapshot generation (L1 and L5)");
    BookMBO book;
    for (int i = 0; i < 6; ++i) {
        book.add_order(BookSide::bid, 100 + i, 100 - i, 10 * (i + 1));
        book.add_order(BookSide::ask, 200 + i, 103 + i, 5  * (i + 1));
    }

    L1Snapshot s = book.l1_snapshot();
    std::cout << "  L1 snapshot: bid " << s.bid_qty << "@" << s.bid_px
              << "  ask " << s.ask_qty << "@" << s.ask_px << "\n\n";

    std::vector<LevelView> bids, asks;
    book.lx_snapshot(5, bids, asks);
    std::cout << "  L5 snapshot:\n";
    std::cout << "    lvl |   bid px   bid qty  #o  |   ask px   ask qty  #o\n";
    for (std::size_t i = 0; i < 5; ++i) {
        char line[160], bb[48] = "      --        --   -", aa[48] = "      --        --   -";
        if (i < bids.size())
            std::snprintf(bb, sizeof(bb), "%8lld %9lld %3d",
                          (long long)bids[i].px, (long long)bids[i].qty, bids[i].num_orders);
        if (i < asks.size())
            std::snprintf(aa, sizeof(aa), "%8lld %9lld %3d",
                          (long long)asks[i].px, (long long)asks[i].qty, asks[i].num_orders);
        std::snprintf(line, sizeof(line), "    %3zu | %s  | %s", i + 1, bb, aa);
        std::cout << line << "\n";
    }
}

static void scenario_8_stress() {
    banner("Scenario 8 - Stress demonstration");
    BookMBO book;
    std::mt19937_64 rng(42);
    std::uniform_int_distribution<int>  side_d(0, 1);
    std::uniform_int_distribution<Price> px_d(950, 1050);
    std::uniform_int_distribution<Size>  qty_d(1, 100);

    const int N = 200000;
    auto t0 = std::chrono::high_resolution_clock::now();
    ExchOrderID id = 1;
    for (int i = 0; i < N; ++i) {
        BookSide side = side_d(rng) ? BookSide::bid : BookSide::ask;
        book.add_order(side, id++, px_d(rng), qty_d(rng));
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    auto st = book.stats();
    std::cout << "  inserted " << N << " orders in " << ms << " ms  ("
              << (ms > 0 ? (N / ms / 1000.0) : 0) << " M orders/sec)\n";
    std::cout << "  live orders : " << st.live_orders << "\n";
    std::cout << "  bid levels  : " << st.bid_levels << "\n";
    std::cout << "  ask levels  : " << st.ask_levels << "\n";
    std::cout << "  trades      : " << st.total_trades
              << "  (traded qty " << st.total_traded_qty << ")\n";
    print_l1(book);
}

static void scenario_9_edge_cases() {
    banner("Scenario 9 - Edge cases");
    BookMBO book;
    book.add_order(BookSide::bid, 1, 100, 10);

    std::cout << "  duplicate id (add #1 again): "
              << res_str(book.add_order(BookSide::bid, 1, 100, 5)) << "\n";

    std::cout << "  cancel non-existent (#999): "
              << res_str(book.cancel_order(BookSide::bid, 999)) << "\n";

    std::cout << "  amend non-existent (#999): "
              << res_str(book.amend_order(BookSide::bid, 999, 100, 5)) << "\n";

    std::cout << "  zero-qty order: "
              << res_str(book.add_order(BookSide::ask, 50, 110, 0)) << "\n";

    std::cout << "  negative-qty order: "
              << res_str(book.add_order(BookSide::ask, 51, 110, -5)) << "\n";

    // Self-cross style: an aggressive buy that crosses the *same participant's*
    // resting ask. This MBO model has no owner/STP concept, so it matches like
    // any other order. We demonstrate it matches cleanly (no crash, valid trade).
    book.add_order(BookSide::ask, 60, 101, 10);   // rest an ask
    std::size_t before = book.trades().size();
    std::cout << "  aggressive BUY 10 @ 101 against resting ASK #60 (self-cross):\n";
    book.add_order(BookSide::bid, 61, 101, 10);
    print_trades(book, before);

    std::cout << "  book NOT in cross state after matching? "
              << (book.in_cross_state() ? "STILL CROSSED (bug!)" : "ok, uncrossed") << "\n";
    book.print();
}

int main() {
    std::cout << "MBO Order Book Engine - demonstration\n";
    scenario_1_basic_insertion();
    scenario_2_level_aggregation();
    scenario_3_amendment();
    scenario_4_cancellation();
    scenario_5_crossing_trade();
    scenario_6_multi_level_sweep();
    scenario_7_snapshots();
    scenario_8_stress();
    scenario_9_edge_cases();
    std::cout << "\nAll scenarios complete.\n";
    return 0;
}
