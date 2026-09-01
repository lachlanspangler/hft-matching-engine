// TWAP execution demo. Liquidates a target position by selling into a seeded
// bid ladder and reports implementation shortfall (arrival mid vs. average
// execution price) in ticks per share. It contrasts two schedules:
//
//   * IMMEDIATE: dump the whole quantity in one marketable order, walking down
//     the book and eating progressively worse prices (market impact).
//   * TWAP: split into equal slices over time; between slices, resting liquidity
//     refreshes (other participants re-post), so patient trading captures
//     top-of-book instead of sweeping deep.
//
// This connects the matching engine to an execution *result* -- the thing an
// optimal-execution researcher actually cares about.

#include <cstdint>
#include <cstdio>

#include "array_book.hpp"
#include "order.hpp"

using namespace lob;

namespace {

OrderId g_id = 1;

struct ExecResult {
    std::uint64_t filled;
    double avg_px;
    double shortfall_per_share;  // arrival_mid - avg_px, positive = cost for a sell
};

// Seed a symmetric ladder: asks above the mid (so the mid is well defined) and a
// deep bid ladder below it for the liquidation to sell into.
void seed_ladder(ArrayBook& book, Price mid, int levels, Quantity size_per_level) {
    auto ignore = [](const Fill&) {};
    for (int i = 1; i <= levels; ++i)
        book.process({OpType::Add, Side::Sell, static_cast<Price>(mid + i), size_per_level, g_id++}, ignore);
    for (int i = 1; i <= levels; ++i)
        book.process({OpType::Add, Side::Buy, static_cast<Price>(mid - i), size_per_level, g_id++}, ignore);
}

ExecResult liquidate(Price mid, int levels, Quantity size_per_level, std::uint64_t total,
                     int slices, bool replenish) {
    ArrayBook book;
    seed_ladder(book, mid, levels, size_per_level);
    const double arrival_mid =
        0.5 * (static_cast<double>(*book.best_bid()) + static_cast<double>(*book.best_ask()));

    std::uint64_t filled = 0;
    double notional = 0.0;
    auto ignore = [](const Fill&) {};

    for (int s = 0; s < slices; ++s) {
        const std::uint64_t remaining_slices = static_cast<std::uint64_t>(slices - s);
        const std::uint64_t slice_qty = (total - filled) / remaining_slices;  // last slice takes the rest
        if (slice_qty == 0) continue;

        book.process({OpType::Market, Side::Sell, 0, static_cast<Quantity>(slice_qty), g_id++},
                     [&](const Fill& f) {
                         filled += f.qty;
                         notional += static_cast<double>(f.qty) * static_cast<double>(f.price);
                     });

        if (replenish && s + 1 < slices) {
            // Liquidity recovers between slices: re-post the bid ladder.
            for (int i = 1; i <= levels; ++i)
                book.process({OpType::Add, Side::Buy, static_cast<Price>(mid - i), size_per_level, g_id++}, ignore);
        }
    }

    const double avg = filled ? notional / static_cast<double>(filled) : arrival_mid;
    return {filled, avg, arrival_mid - avg};
}

}  // namespace

int main() {
    constexpr Price kMid = 10'000;
    constexpr int kLevels = 300;
    constexpr Quantity kSizePerLevel = 50;
    constexpr std::uint64_t kTarget = 6'000;

    const ExecResult dump = liquidate(kMid, kLevels, kSizePerLevel, kTarget, /*slices=*/1, /*replenish=*/false);
    const ExecResult twap = liquidate(kMid, kLevels, kSizePerLevel, kTarget, /*slices=*/20, /*replenish=*/true);

    std::printf("Liquidation demo: sell %llu shares, arrival mid = %d\n\n",
                (unsigned long long)kTarget, kMid);
    std::printf("%-12s %10s %12s %18s\n", "schedule", "filled", "avg px", "shortfall/share");
    std::printf("%-12s %10llu %12.3f %18.3f\n", "IMMEDIATE", (unsigned long long)dump.filled,
                dump.avg_px, dump.shortfall_per_share);
    std::printf("%-12s %10llu %12.3f %18.3f\n", "TWAP(20)", (unsigned long long)twap.filled,
                twap.avg_px, twap.shortfall_per_share);

    if (dump.shortfall_per_share > 0.0) {
        const double improvement =
            100.0 * (dump.shortfall_per_share - twap.shortfall_per_share) / dump.shortfall_per_share;
        std::printf("\nTWAP reduced shortfall by %.1f%% vs. dumping into the book.\n", improvement);
    }
    return 0;
}
