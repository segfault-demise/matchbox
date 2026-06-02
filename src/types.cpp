#include "matchbox/types.h"

namespace mb {

const char* to_string(OrdType t) {
    switch (t) {
        case OrdType::limit:      return "LIMIT";
        case OrdType::market:     return "MARKET";
        case OrdType::stop:       return "STOP";
        case OrdType::stop_limit: return "STOP_LIMIT";
    }
    return "?";
}

const char* to_string(TIF t) {
    switch (t) {
        case TIF::gtc: return "GTC";
        case TIF::day: return "DAY";
        case TIF::ioc: return "IOC";
        case TIF::fok: return "FOK";
    }
    return "?";
}

const char* to_string(STP p) {
    switch (p) {
        case STP::none:            return "NONE";
        case STP::cancel_resting:  return "CANCEL_RESTING";
        case STP::cancel_incoming: return "CANCEL_INCOMING";
        case STP::cancel_both:     return "CANCEL_BOTH";
    }
    return "?";
}

const char* to_string(MatchPolicy p) {
    switch (p) {
        case MatchPolicy::fifo:     return "FIFO";
        case MatchPolicy::pro_rata: return "PRO_RATA";
    }
    return "?";
}

const char* to_string(OrdStatus s) {
    switch (s) {
        case OrdStatus::new_:             return "NEW";
        case OrdStatus::partially_filled: return "PARTIALLY_FILLED";
        case OrdStatus::filled:           return "FILLED";
        case OrdStatus::canceled:         return "CANCELED";
        case OrdStatus::replaced:         return "REPLACED";
        case OrdStatus::rejected:         return "REJECTED";
        case OrdStatus::expired:          return "EXPIRED";
        case OrdStatus::triggered:        return "TRIGGERED";
    }
    return "?";
}

const char* to_string(ExecType e) {
    switch (e) {
        case ExecType::accepted:     return "ACCEPTED";
        case ExecType::trade:        return "TRADE";
        case ExecType::canceled:     return "CANCELED";
        case ExecType::replaced:     return "REPLACED";
        case ExecType::rejected:     return "REJECTED";
        case ExecType::expired:      return "EXPIRED";
        case ExecType::triggered:    return "TRIGGERED";
        case ExecType::stp_canceled: return "STP_CANCELED";
    }
    return "?";
}

} // namespace mb
