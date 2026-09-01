#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

// Fixed-bucket latency histogram with 1 ns resolution. Recording is a single
// array increment, so it perturbs the measured hot path far less than pushing
// every sample into a growable buffer. Samples at or above `range_ns` land in a
// single overflow bucket (tracked separately for an exact max).
class LatencyHistogram {
public:
    explicit LatencyHistogram(std::uint64_t range_ns = 1u << 16)
        : counts_(range_ns, 0), range_ns_(range_ns) {}

    inline void record(std::uint64_t ns) {
        if (ns >= range_ns_) {
            ++overflow_;
            if (ns > max_ns_) max_ns_ = ns;
            sum_ns_ += ns;
            ++total_;
            return;
        }
        ++counts_[ns];
        if (ns > max_ns_) max_ns_ = ns;
        sum_ns_ += ns;
        ++total_;
    }

    std::uint64_t count() const { return total_; }
    std::uint64_t max() const { return max_ns_; }
    double mean() const { return total_ ? static_cast<double>(sum_ns_) / total_ : 0.0; }
    std::uint64_t range() const { return range_ns_; }
    std::uint64_t overflow_count() const { return overflow_; }

    // Visit every non-empty in-range bucket as (latency_ns, count). Overflow
    // samples (>= range) are reported separately via overflow_count().
    template <class F>
    void for_each_bucket(F&& f) const {
        for (std::size_t ns = 0; ns < counts_.size(); ++ns) {
            if (counts_[ns]) f(static_cast<std::uint64_t>(ns), counts_[ns]);
        }
    }

    // Smallest latency at or below which `p` fraction of samples fall.
    std::uint64_t percentile(double p) const {
        if (total_ == 0) return 0;
        const std::uint64_t target =
            static_cast<std::uint64_t>(p * static_cast<double>(total_));
        std::uint64_t cumulative = 0;
        for (std::size_t ns = 0; ns < counts_.size(); ++ns) {
            cumulative += counts_[ns];
            if (cumulative >= target) return static_cast<std::uint64_t>(ns);
        }
        return max_ns_;  // target falls in the overflow region
    }

private:
    std::vector<std::uint64_t> counts_;
    std::uint64_t range_ns_;
    std::uint64_t overflow_ = 0;
    std::uint64_t total_ = 0;
    std::uint64_t sum_ns_ = 0;
    std::uint64_t max_ns_ = 0;
};

}  // namespace lob
