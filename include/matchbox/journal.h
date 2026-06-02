#ifndef MATCHBOX_JOURNAL_H
#define MATCHBOX_JOURNAL_H

// =============================================================================
// Deterministic command journal.
//
// We journal the INPUT command stream, not the output state. Because the engine
// uses a logical clock and a monotonic sequencer, replaying the identical
// command stream into a fresh exchange reproduces identical state and an
// identical event stream -- which is exactly how real venues do crash recovery
// and "golden" regression testing.
//
// The on-disk format is a simple, line-oriented text format (easy to inspect,
// diff, and hand-edit for tests).
// =============================================================================

#include "matchbox/order_book.h"
#include "matchbox/risk.h"

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace mb {

struct Command {
    enum class Kind { def_symbol, set_risk, new_order, cancel, amend, advance, end_session };
    Kind kind = Kind::new_order;

    // def_symbol
    SymbolId    sym = 0;
    std::string name;
    MatchPolicy policy = MatchPolicy::fifo;

    // set_risk
    AccountId   account = 0;
    RiskLimits  limits{};

    // new_order
    NewOrder    order{};

    // cancel / amend
    OrderId     order_id = 0;
    Price       px = 0;
    Qty         qty = 0;

    // advance
    Ts          dt = 0;
};

class Journal {
public:
    void append(const Command& c) { m_cmds.push_back(c); }
    const std::vector<Command>& commands() const { return m_cmds; }
    std::size_t size() const { return m_cmds.size(); }
    void clear() { m_cmds.clear(); }

    bool save(const std::string& path) const {
        std::ofstream f(path);
        if (!f) return false;
        for (const Command& c : m_cmds) f << serialize(c) << "\n";
        return true;
    }

    bool load(const std::string& path) {
        std::ifstream f(path);
        if (!f) return false;
        m_cmds.clear();
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            Command c;
            if (deserialize(line, c)) m_cmds.push_back(c);
        }
        return true;
    }

    static std::string serialize(const Command& c) {
        std::ostringstream o;
        switch (c.kind) {
            case Command::Kind::def_symbol:
                o << "SYM " << c.sym << " " << c.name << " " << (int)c.policy; break;
            case Command::Kind::set_risk:
                o << "RISK " << c.account << " " << c.limits.max_order_qty << " "
                  << c.limits.max_order_notional << " " << c.limits.max_position << " "
                  << c.limits.price_band_bps; break;
            case Command::Kind::new_order:
                o << "NEW " << c.sym << " " << c.order.account
                  << " " << c.order.cl << " " << (int)c.order.side << " " << (int)c.order.type
                  << " " << (int)c.order.tif << " " << c.order.px << " " << c.order.qty
                  << " " << c.order.stop_px << " " << (int)c.order.post_only
                  << " " << (int)c.order.stp; break;
            case Command::Kind::cancel:
                o << "CXL " << c.sym << " " << c.account << " " << c.order_id; break;
            case Command::Kind::amend:
                o << "AMD " << c.sym << " " << c.account << " " << c.order_id << " "
                  << c.px << " " << c.qty; break;
            case Command::Kind::advance:
                o << "ADV " << c.dt; break;
            case Command::Kind::end_session:
                o << "EOS"; break;
        }
        return o.str();
    }

    static bool deserialize(const std::string& line, Command& c) {
        std::istringstream in(line);
        std::string tag; in >> tag;
        if (tag == "SYM") {
            c.kind = Command::Kind::def_symbol; int pol;
            in >> c.sym >> c.name >> pol; c.policy = (MatchPolicy)pol; return true;
        } else if (tag == "RISK") {
            c.kind = Command::Kind::set_risk;
            in >> c.account >> c.limits.max_order_qty >> c.limits.max_order_notional
               >> c.limits.max_position >> c.limits.price_band_bps; return true;
        } else if (tag == "NEW") {
            c.kind = Command::Kind::new_order;
            int side, type, tif, po, stp;
            in >> c.sym >> c.order.account >> c.order.cl >> side >> type >> tif
               >> c.order.px >> c.order.qty >> c.order.stop_px >> po >> stp;
            c.order.side = (Side)side; c.order.type = (OrdType)type; c.order.tif = (TIF)tif;
            c.order.post_only = (bool)po; c.order.stp = (STP)stp; return true;
        } else if (tag == "CXL") {
            c.kind = Command::Kind::cancel;
            in >> c.sym >> c.account >> c.order_id; return true;
        } else if (tag == "AMD") {
            c.kind = Command::Kind::amend;
            in >> c.sym >> c.account >> c.order_id >> c.px >> c.qty; return true;
        } else if (tag == "ADV") {
            c.kind = Command::Kind::advance; in >> c.dt; return true;
        } else if (tag == "EOS") {
            c.kind = Command::Kind::end_session; return true;
        }
        return false;
    }

private:
    std::vector<Command> m_cmds;
};

} // namespace mb

#endif // MATCHBOX_JOURNAL_H
