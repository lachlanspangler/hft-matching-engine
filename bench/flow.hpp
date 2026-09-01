#pragma once

#include <cstdint>
#include <random>
#include <vector>

#include "order.hpp"

namespace lob {

// Deterministic synthetic order flow. The stream is generated once, up front,
// and stored in a flat vector so that generation cost never leaks into the
// timed section of the benchmark. The mix (adds / cancels / marketables) and a
// price band that straddles the mid keep both the resting path and the matching
// path busy, which is what we actually want to stress.
struct FlowConfig {
    std::size_t count = 5'000'000;
    Price mid = 10'000;
    Price band = 50;           // limit prices land within +/- band of mid
    Quantity max_qty = 100;
    unsigned add_pct = 70;     // remainder split between cancel and market
    unsigned cancel_pct = 20;  // market gets whatever is left (here 10%)
    std::uint64_t seed = 0x9E3779B97F4A7C15ull;
};

// Extra knobs for the bursty generator (below).
struct BurstConfig {
    unsigned burst_start_per_10k = 5;  // chance/10k of entering a burst each step
    std::size_t burst_len = 200;       // commands per burst
    Quantity burst_qty_mult = 8;       // marketable size multiplier during a burst
};

inline std::vector<Command> generate_flow(const FlowConfig& cfg) {
    std::mt19937_64 rng(cfg.seed);
    std::uniform_int_distribution<int> pct(0, 99);
    std::uniform_int_distribution<int> offset(-cfg.band, cfg.band);
    std::uniform_int_distribution<std::uint32_t> qty(1, cfg.max_qty);
    std::uniform_int_distribution<int> coin(0, 1);

    std::vector<Command> flow;
    flow.reserve(cfg.count);

    OrderId next_id = 1;
    for (std::size_t i = 0; i < cfg.count; ++i) {
        const int roll = pct(rng);
        const Side side = coin(rng) ? Side::Buy : Side::Sell;

        if (roll < static_cast<int>(cfg.add_pct)) {
            flow.push_back(Command{OpType::Add, side, cfg.mid + offset(rng), qty(rng), next_id++});
        } else if (roll < static_cast<int>(cfg.add_pct + cfg.cancel_pct)) {
            // Cancel some earlier id. It may already be filled or cancelled;
            // the engine treats an unknown id as a no-op, which is realistic.
            const OrderId victim = next_id > 1
                ? 1 + (rng() % (next_id - 1))
                : 0;
            flow.push_back(Command{OpType::Cancel, side, 0, 0, victim});
        } else {
            flow.push_back(Command{OpType::Market, side, 0, qty(rng), next_id++});
        }
    }
    return flow;
}

// Clustered order flow. Most of the time it looks like the uniform stream, but
// it periodically enters a "burst": a run of large marketable orders that sweep
// several price levels at once. Real markets are bursty, and it is the bursts
// -- deep sweeps, sudden book depletion -- that drive the latency tail, so this
// is a more honest stress test than uniform flow. Still fully deterministic.
inline std::vector<Command> generate_bursty_flow(const FlowConfig& cfg,
                                                 const BurstConfig& burst = {}) {
    std::mt19937_64 rng(cfg.seed ^ 0xD1B54A32D192ED03ull);
    std::uniform_int_distribution<int> per10k(0, 9999);
    std::uniform_int_distribution<int> offset(-cfg.band, cfg.band);
    std::uniform_int_distribution<std::uint32_t> qty(1, cfg.max_qty);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_int_distribution<int> pct(0, 99);

    std::vector<Command> flow;
    flow.reserve(cfg.count);

    OrderId next_id = 1;
    std::size_t burst_remaining = 0;
    for (std::size_t i = 0; i < cfg.count; ++i) {
        const Side side = coin(rng) ? Side::Buy : Side::Sell;

        if (burst_remaining == 0 &&
            per10k(rng) < static_cast<int>(burst.burst_start_per_10k)) {
            burst_remaining = burst.burst_len;
        }

        if (burst_remaining > 0) {
            --burst_remaining;
            // Aggressive, oversized marketable orders that sweep the book.
            flow.push_back(Command{OpType::Market, side, 0,
                                   qty(rng) * burst.burst_qty_mult, next_id++});
            continue;
        }

        // Calm regime: mostly resting adds so bursts have liquidity to hit.
        if (pct(rng) < 85) {
            flow.push_back(Command{OpType::Add, side, cfg.mid + offset(rng), qty(rng), next_id++});
        } else {
            const OrderId victim = next_id > 1 ? 1 + (rng() % (next_id - 1)) : 0;
            flow.push_back(Command{OpType::Cancel, side, 0, 0, victim});
        }
    }
    return flow;
}

}  // namespace lob
