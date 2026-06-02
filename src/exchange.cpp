#include "matchbox/exchange.h"

#include <algorithm>
#include <chrono>

namespace mb {

void Exchange::define_symbol(const SymbolConfig& cfg) {
    auto [it, ins] = m_books.try_emplace(cfg.id, cfg.candle_interval_ns);
    SymBook& sb = it->second;
    sb.cfg = cfg;
    sb.book = std::make_unique<OrderBook>(cfg.id, m_seq, m_reports, m_tape, cfg.policy);
    m_by_name[cfg.name] = cfg.id;
    if (m_journal_on) {
        Command c; c.kind = Command::Kind::def_symbol;
        c.sym = cfg.id; c.name = cfg.name; c.policy = cfg.policy;
        m_journal.append(c);
    }
}

void Exchange::set_risk(AccountId acct, const RiskLimits& lim) {
    m_risk.set_limits(acct, lim);
    if (m_journal_on) {
        Command c; c.kind = Command::Kind::set_risk; c.account = acct; c.limits = lim;
        m_journal.append(c);
    }
}

void Exchange::post_process(std::size_t report_from, std::size_t tape_from, SymbolId sym) {
    for (std::size_t i = report_from; i < m_reports.size(); ++i) {
        const ExecReport& r = m_reports[i];
        if (r.exec_type == ExecType::trade && r.last_qty > 0) {
            m_accounts.on_fill(r.account, sym, r.side, r.last_px, r.last_qty);
        }
    }
    MarketData& md = m_books.at(sym).md;
    for (std::size_t i = tape_from; i < m_tape.size(); ++i) {
        md.on_trade(m_tape[i]);
    }
}

OrderId Exchange::submit(SymbolId sym, AccountId acct, Side side, OrdType type, TIF tif,
                         Price px, Qty qty, Price stop_px, bool post_only,
                         STP stp, ClOrdId cl) {
    auto t0 = std::chrono::steady_clock::now();

    auto bit = m_books.find(sym);
    if (bit == m_books.end()) {
        ExecReport& r = m_reports.emplace_back();
        r.exec_type = ExecType::rejected; r.status = OrdStatus::rejected;
        r.account = acct; r.side = side; r.order_px = px; r.order_qty = qty;
        r.ts = m_seq.now(); r.seq = m_seq.next_seq(); r.text = "unknown symbol";
        return kNoOrder;
    }
    SymBook& sb = bit->second;

    const bool market = (type == OrdType::market);

    // --- pre-trade risk ---
    Price ref_px = 0;
    if (sb.book->has_last()) ref_px = sb.book->last_trade_px();
    else if (sb.book->has_bid() && sb.book->has_ask())
        ref_px = (sb.book->best_bid() + sb.book->best_ask()) / 2;

    Qty cur_pos = 0;
    if (const Position* p = m_accounts.get(acct, sym)) cur_pos = p->qty;

    NewOrderView v{acct, side, px, qty, market, ref_px, cur_pos, m_risk.limits(acct)};
    RiskResult rr = check_risk(v);
    if (rr != RiskResult::ok) {
        ExecReport& r = m_reports.emplace_back();
        r.exec_type = ExecType::rejected; r.status = OrdStatus::rejected;
        r.symbol = sym; r.account = acct; r.side = side; r.order_px = px; r.order_qty = qty;
        r.ts = m_seq.now(); r.seq = m_seq.next_seq();
        r.text = std::string("risk: ") + to_string(rr);
        return kNoOrder;
    }

    // --- assign id, journal, submit ---
    OrderId oid = m_next_order_id++;
    NewOrder o;
    o.id = oid; o.cl = cl; o.account = acct; o.side = side; o.type = type;
    o.tif = tif; o.px = px; o.qty = qty; o.stop_px = stop_px;
    o.post_only = post_only; o.stp = stp;

    if (m_journal_on) {
        Command c; c.kind = Command::Kind::new_order; c.sym = sym;
        c.order = o; c.order.id = 0; // id reassigned on replay
        m_journal.append(c);
    }

    std::size_t rf = m_reports.size(), tf = m_tape.size();
    sb.book->submit(o);
    post_process(rf, tf, sym);

    auto t1 = std::chrono::steady_clock::now();
    m_lat.record((std::uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return oid;
}

bool Exchange::cancel(SymbolId sym, AccountId acct, OrderId order_id) {
    auto bit = m_books.find(sym);
    if (bit == m_books.end()) return false;
    if (m_journal_on) {
        Command c; c.kind = Command::Kind::cancel; c.sym = sym;
        c.account = acct; c.order_id = order_id; m_journal.append(c);
    }
    std::size_t rf = m_reports.size(), tf = m_tape.size();
    bool ok = bit->second.book->cancel(order_id, acct);
    post_process(rf, tf, sym);
    return ok;
}

bool Exchange::amend(SymbolId sym, AccountId acct, OrderId order_id, Price px, Qty qty) {
    auto bit = m_books.find(sym);
    if (bit == m_books.end()) return false;
    if (m_journal_on) {
        Command c; c.kind = Command::Kind::amend; c.sym = sym;
        c.account = acct; c.order_id = order_id; c.px = px; c.qty = qty;
        m_journal.append(c);
    }
    std::size_t rf = m_reports.size(), tf = m_tape.size();
    bool ok = bit->second.book->amend(order_id, acct, px, qty);
    post_process(rf, tf, sym);
    return ok;
}

void Exchange::end_session() {
    for (auto& [id, sb] : m_books) {
        std::size_t rf = m_reports.size(), tf = m_tape.size();
        sb.book->expire_day_orders();
        post_process(rf, tf, id);
    }
    if (m_journal_on) { Command c; c.kind = Command::Kind::end_session; m_journal.append(c); }
}

void Exchange::replay(const Journal& j) {
    for (const Command& c : j.commands()) {
        switch (c.kind) {
            case Command::Kind::def_symbol: {
                SymbolConfig cfg; cfg.id = c.sym; cfg.name = c.name; cfg.policy = c.policy;
                define_symbol(cfg); break;
            }
            case Command::Kind::set_risk:
                set_risk(c.account, c.limits); break;
            case Command::Kind::new_order:
                submit(c.sym, c.order.account, c.order.side, c.order.type, c.order.tif,
                       c.order.px, c.order.qty, c.order.stop_px, c.order.post_only,
                       c.order.stp, c.order.cl); break;
            case Command::Kind::cancel:
                cancel(c.sym, c.account, c.order_id); break;
            case Command::Kind::amend:
                amend(c.sym, c.account, c.order_id, c.px, c.qty); break;
            case Command::Kind::advance:
                advance_time(c.dt); break;
            case Command::Kind::end_session:
                end_session(); break;
        }
    }
}

SymbolId Exchange::symbol_id(const std::string& name) const {
    auto it = m_by_name.find(name);
    return it == m_by_name.end() ? 0 : it->second;
}

std::vector<SymbolId> Exchange::symbols() const {
    std::vector<SymbolId> v;
    for (auto& [id, sb] : m_books) v.push_back(id);
    std::sort(v.begin(), v.end());
    return v;
}

} // namespace mb
