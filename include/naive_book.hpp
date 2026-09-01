#pragma once

#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "order.hpp"

namespace lob {

// Baseline matching engine. Straightforward, allocation-heavy, and written the
// way most people first reach for: an ordered map of price levels, each holding
// a std::list of resting orders, plus a hash map from order id to its location
// for O(1)-ish cancels. Correct and readable; the array_book version exists to
// beat it. This is the "before" in the benchmark.
class NaiveBook {
public:
    struct Resting {
        OrderId id;
        Quantity qty;
    };

    // Bids sorted high-to-low, asks low-to-high, so begin() is always the best.
    using BidLevels = std::map<Price, std::list<Resting>, std::greater<Price>>;
    using AskLevels = std::map<Price, std::list<Resting>, std::less<Price>>;

    template <class OnFill>
    void process(const Command& cmd, OnFill&& on_fill) {
        switch (cmd.type) {
            case OpType::Add:
                if (cmd.side == Side::Buy) {
                    add<Side::Buy>(cmd, std::forward<OnFill>(on_fill), /*rest=*/true);
                } else {
                    add<Side::Sell>(cmd, std::forward<OnFill>(on_fill), /*rest=*/true);
                }
                break;
            case OpType::Market:
                if (cmd.side == Side::Buy) {
                    add<Side::Buy>(cmd, std::forward<OnFill>(on_fill), /*rest=*/false);
                } else {
                    add<Side::Sell>(cmd, std::forward<OnFill>(on_fill), /*rest=*/false);
                }
                break;
            case OpType::Cancel:
                cancel(cmd.id);
                break;
            case OpType::Modify:
                modify(cmd, std::forward<OnFill>(on_fill));
                break;
        }
    }

    bool empty() const { return bids_.empty() && asks_.empty(); }
    std::size_t resting_count() const { return index_.size(); }

    std::optional<Price> best_bid() const {
        return bids_.empty() ? std::nullopt : std::optional<Price>(bids_.begin()->first);
    }
    std::optional<Price> best_ask() const {
        return asks_.empty() ? std::nullopt : std::optional<Price>(asks_.begin()->first);
    }

    // Top-N levels on one side, best first, each with aggregate resting size.
    std::vector<std::pair<Price, Quantity>> depth(Side side, int levels) const {
        std::vector<std::pair<Price, Quantity>> out;
        auto collect = [&](const auto& book_side) {
            for (const auto& [px, queue] : book_side) {
                if (static_cast<int>(out.size()) >= levels) break;
                Quantity vol = 0;
                for (const auto& r : queue) vol += r.qty;
                out.emplace_back(px, vol);
            }
        };
        if (side == Side::Buy) collect(bids_);
        else collect(asks_);
        return out;
    }

    // Order-book imbalance over the top N levels: +1 all bid, -1 all ask.
    double imbalance(int levels) const {
        std::uint64_t bid_vol = 0, ask_vol = 0;
        for (const auto& [px, v] : depth(Side::Buy, levels)) bid_vol += v;
        for (const auto& [px, v] : depth(Side::Sell, levels)) ask_vol += v;
        const std::uint64_t total = bid_vol + ask_vol;
        return total == 0 ? 0.0
                          : (static_cast<double>(bid_vol) - static_cast<double>(ask_vol)) /
                                static_cast<double>(total);
    }

private:
    struct Locator {
        Side side;
        Price price;
        std::list<Resting>::iterator it;
    };

    template <Side S, class OnFill>
    void add(const Command& cmd, OnFill&& on_fill, bool rest) {
        Quantity remaining = cmd.qty;

        if constexpr (S == Side::Buy) {
            // Cross against asks while the incoming buy is marketable.
            while (remaining > 0 && !asks_.empty()) {
                auto level = asks_.begin();
                if (cmd.type == OpType::Add && level->first > cmd.price) break;
                remaining = match_level(level->first, level->second, cmd.id, remaining,
                                        std::forward<OnFill>(on_fill));
                if (level->second.empty()) asks_.erase(level);
            }
            if (rest && remaining > 0) rest_order<Side::Buy>(cmd.price, cmd.id, remaining);
        } else {
            while (remaining > 0 && !bids_.empty()) {
                auto level = bids_.begin();
                if (cmd.type == OpType::Add && level->first < cmd.price) break;
                remaining = match_level(level->first, level->second, cmd.id, remaining,
                                        std::forward<OnFill>(on_fill));
                if (level->second.empty()) bids_.erase(level);
            }
            if (rest && remaining > 0) rest_order<Side::Sell>(cmd.price, cmd.id, remaining);
        }
    }

    // Consume resting orders at one price level in FIFO order. Returns the
    // incoming quantity still unfilled.
    template <class OnFill>
    Quantity match_level(Price px, std::list<Resting>& queue, OrderId taker,
                         Quantity remaining, OnFill&& on_fill) {
        while (remaining > 0 && !queue.empty()) {
            Resting& front = queue.front();
            Quantity traded = front.qty < remaining ? front.qty : remaining;
            on_fill(Fill{front.id, taker, px, traded});
            front.qty -= traded;
            remaining -= traded;
            if (front.qty == 0) {
                index_.erase(front.id);
                queue.pop_front();
            }
        }
        return remaining;
    }

    template <Side S>
    void rest_order(Price px, OrderId id, Quantity qty) {
        if constexpr (S == Side::Buy) {
            auto& queue = bids_[px];
            queue.push_back(Resting{id, qty});
            index_[id] = Locator{S, px, std::prev(queue.end())};
        } else {
            auto& queue = asks_[px];
            queue.push_back(Resting{id, qty});
            index_[id] = Locator{S, px, std::prev(queue.end())};
        }
    }

    // Cancel/replace. A pure size reduction at the same price keeps the order's
    // place in the FIFO queue; any price change or size increase loses time
    // priority (cancel + re-add at the tail), and a repriced order matches
    // immediately if it now crosses. An unknown id is a no-op.
    template <class OnFill>
    void modify(const Command& cmd, OnFill&& on_fill) {
        auto found = index_.find(cmd.id);
        if (found == index_.end()) return;
        const Locator loc = found->second;

        if (cmd.price == loc.price && cmd.qty > 0 && cmd.qty <= loc.it->qty) {
            loc.it->qty = cmd.qty;  // shrink in place, keep priority
            return;
        }

        const Side side = loc.side;
        cancel(cmd.id);
        if (cmd.qty == 0) return;
        const Command re{OpType::Add, side, cmd.price, cmd.qty, cmd.id};
        if (side == Side::Buy) add<Side::Buy>(re, std::forward<OnFill>(on_fill), true);
        else add<Side::Sell>(re, std::forward<OnFill>(on_fill), true);
    }

    void cancel(OrderId id) {
        auto found = index_.find(id);
        if (found == index_.end()) return;
        const Locator loc = found->second;
        if (loc.side == Side::Buy) {
            auto level = bids_.find(loc.price);
            if (level != bids_.end()) {
                level->second.erase(loc.it);
                if (level->second.empty()) bids_.erase(level);
            }
        } else {
            auto level = asks_.find(loc.price);
            if (level != asks_.end()) {
                level->second.erase(loc.it);
                if (level->second.empty()) asks_.erase(level);
            }
        }
        index_.erase(found);
    }

    BidLevels bids_;
    AskLevels asks_;
    std::unordered_map<OrderId, Locator> index_;
};

}  // namespace lob
