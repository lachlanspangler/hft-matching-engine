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

}  // namespace lob
