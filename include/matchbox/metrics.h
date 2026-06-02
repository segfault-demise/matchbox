#ifndef MATCHBOX_METRICS_H
#define MATCHBOX_METRICS_H

// =============================================================================
// Lightweight latency metrics. A fixed log-spaced histogram records per-command
// processing time (nanoseconds) without any per-sample allocation, and exposes
// percentile / min / max / mean queries -- the standard way to characterise a
// low-latency system (you care about p99/p999, not just the average).
// =============================================================================

#include <array>
#include <cstdint>
#include <string>

namespace mb {

class LatencyHistogram {
public:
    static constexpr int kBuckets = 64; // covers ~1ns .. ~9e18ns

    void record(std::uint64_t ns) {
        ++m_count;
        m_sum += ns;
        if (ns < m_min) m_min = ns;
        if (ns > m_max) m_max = ns;
        int b = bucket(ns);
        ++m_h[b];
    }

    std::uint64_t count() const { return m_count; }
    std::uint64_t min()   const { return m_count ? m_min : 0; }
    std::uint64_t max()   const { return m_max; }
    double        mean()  const { return m_count ? (double)m_sum / m_count : 0.0; }

    // approximate percentile (bucket upper bound), p in [0,100]
    std::uint64_t percentile(double p) const {
        if (!m_count) return 0;
        std::uint64_t target = (std::uint64_t)(p / 100.0 * m_count);
        std::uint64_t cum = 0;
        for (int b = 0; b < kBuckets; ++b) {
            cum += m_h[b];
            if (cum >= target) return bucket_upper(b);
        }
        return m_max;
    }

    void reset() { *this = LatencyHistogram(); }

private:
    static int bucket(std::uint64_t ns) {
        int b = 0;
        while (ns > 1 && b < kBuckets - 1) { ns >>= 1; ++b; }
        return b;
    }
    static std::uint64_t bucket_upper(int b) {
        return (b >= 63) ? UINT64_MAX : ((std::uint64_t)1 << b);
    }

    std::array<std::uint64_t, kBuckets> m_h{};
    std::uint64_t m_count = 0, m_sum = 0;
    std::uint64_t m_min = UINT64_MAX, m_max = 0;
};

} // namespace mb

#endif // MATCHBOX_METRICS_H
