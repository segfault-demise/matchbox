// =============================================================================
// MatchBox replay tool. Loads a journal file, replays the command stream into
// a fresh exchange, and prints the reconstructed state -- demonstrating
// crash-recovery / golden-file determinism.   usage: replay <journal-file>
// =============================================================================

#include "matchbox/exchange.h"
#include "util.h"
#include <cstdio>

using namespace mb;

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: %s <journal-file>\n", argv[0]); return 2; }

    Journal j;
    if (!j.load(argv[1])) { std::printf("could not open %s\n", argv[1]); return 1; }
    std::printf("loaded %zu commands from %s\n", j.size(), argv[1]);

    Exchange ex(false);
    ex.replay(j);

    int trades = 0;
    for (const auto& r : ex.reports()) if (r.exec_type == ExecType::trade) ++trades;
    std::printf("replayed -> %zu exec reports, %d trade legs, %zu prints\n",
                ex.reports().size(), trades, ex.tape().size());

    for (SymbolId s : ex.symbols()) {
        print_rule(ex.symbol_name(s).c_str());
        print_l2(ex.book(s), 6);
        const MarketData& md = ex.md(s);
        std::printf("        vol=%lld vwap=%.2f trades=%llu\n",
            (long long)md.volume(), md.vwap(), (unsigned long long)md.trade_count());
    }
    return 0;
}
