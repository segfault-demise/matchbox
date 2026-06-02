#ifndef MATCHBOX_APP_UTIL_H
#define MATCHBOX_APP_UTIL_H

#include "matchbox/exchange.h"
#include <cstdio>
#include <vector>

namespace mb {

inline void print_rule(const char* title = nullptr) {
    if (title) std::printf("\n\033[1m== %s ==\033[0m\n", title);
    else       std::printf("--------------------------------------------------\n");
}

inline void print_l2(const OrderBook& ob, int depth = 5) {
    std::vector<OrderBook::DepthLevel> bids, asks;
    ob.depth(Side::buy, depth, bids);
    ob.depth(Side::sell, depth, asks);
    std::printf("        %-22s | %-22s\n", "BIDS (px x qty [n])", "ASKS (px x qty [n])");
    int rows = (int)std::max(bids.size(), asks.size());
    for (int i = 0; i < rows; ++i) {
        char lb[40] = "", rb[40] = "";
        if (i < (int)bids.size())
            std::snprintf(lb, sizeof lb, "%8lld x %-6lld [%d]",
                (long long)bids[i].px, (long long)bids[i].qty, bids[i].orders);
        if (i < (int)asks.size())
            std::snprintf(rb, sizeof rb, "%8lld x %-6lld [%d]",
                (long long)asks[i].px, (long long)asks[i].qty, asks[i].orders);
        std::printf("        %-22s | %-22s\n", lb, rb);
    }
    if (ob.has_last())
        std::printf("        last=%lld\n", (long long)ob.last_trade_px());
}

inline void print_reports(const std::vector<ExecReport>& rs, std::size_t from) {
    for (std::size_t i = from; i < rs.size(); ++i) {
        const ExecReport& r = rs[i];
        if (r.exec_type == ExecType::trade) {
            std::printf("    TRADE   ord#%llu %-4s %lld @ %lld  (leaves %lld) vs #%llu\n",
                (unsigned long long)r.order_id, to_string(r.side),
                (long long)r.last_qty, (long long)r.last_px,
                (long long)r.leaves_qty, (unsigned long long)r.contra);
        } else {
            std::printf("    %-8s ord#%llu %-4s px=%lld qty=%lld leaves=%lld %s\n",
                to_string(r.exec_type), (unsigned long long)r.order_id, to_string(r.side),
                (long long)r.order_px, (long long)r.order_qty, (long long)r.leaves_qty,
                r.text.c_str());
        }
    }
}

} // namespace mb

#endif
