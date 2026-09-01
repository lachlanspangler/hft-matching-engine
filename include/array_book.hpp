#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "order.hpp"
#include "pool.hpp"

namespace lob {

// Cache-friendly matching engine. Price levels live in one contiguous array
// indexed directly by (price - min_price): finding a level is a subtraction and
// a load, never a tree walk. Each level is an intrusive FIFO queue of order
// nodes drawn from an ObjectPool, so resting/cancelling touches no allocator.
// Order-id lookup for cancels is a flat vector indexed by id (ids are dense),
// so cancel is a couple of array loads instead of a hash probe.
//
// The book operates over a fixed price domain [min_price, max_price]. In a real
// venue this is the instrument's price band; here the benchmark sizes it to the
// generated flow. Orders outside the domain are rejected (returned unfilled).
class ArrayBook {
public:
    struct Node {
        OrderId id;
        Quantity qty;
        std::uint32_t next;  // intrusive FIFO links (pool indices)
        std::uint32_t prev;
        std::int32_t level;  // ladder index, for O(1) cancel
        Side side;
    };

    ArrayBook(Price min_price = 0, Price max_price = 65'535,
              std::size_t expected_orders = 1u << 20)
        : min_price_(min_price),
          levels_(static_cast<std::size_t>(max_price - min_price + 1)),
          pool_(expected_orders),
          id_to_node_(expected_orders, kNil) {}

    template <class OnFill>
    void process(const Command& cmd, OnFill&& on_fill) {
        switch (cmd.type) {
            case OpType::Add:
                if (cmd.side == Side::Buy)
                    add<Side::Buy>(cmd.price, cmd.qty, cmd.id, /*rest=*/true, on_fill);
                else
                    add<Side::Sell>(cmd.price, cmd.qty, cmd.id, /*rest=*/true, on_fill);
                break;
            case OpType::Market:
                if (cmd.side == Side::Buy)
                    add<Side::Buy>(max_price(), cmd.qty, cmd.id, /*rest=*/false, on_fill);
                else
                    add<Side::Sell>(min_price_, cmd.qty, cmd.id, /*rest=*/false, on_fill);
                break;
            case OpType::Cancel:
                cancel(cmd.id);
                break;
            case OpType::Modify:
                modify(cmd, on_fill);
                break;
        }
    }

    bool empty() const { return best_bid_ < 0 && best_ask_ < 0; }
    std::size_t resting_count() const { return live_; }

    std::optional<Price> best_bid() const {
        return best_bid_ < 0 ? std::nullopt : std::optional<Price>(min_price_ + best_bid_);
    }
    std::optional<Price> best_ask() const {
        return best_ask_ < 0 ? std::nullopt : std::optional<Price>(min_price_ + best_ask_);
    }

    // Top-N occupied levels on one side, best first, with aggregate size.
    std::vector<std::pair<Price, Quantity>> depth(Side side, int levels) const {
        std::vector<std::pair<Price, Quantity>> out;
        if (side == Side::Buy) {
            for (std::int32_t li = best_bid_; li >= 0 && static_cast<int>(out.size()) < levels; --li) {
                if (levels_[li].head != kNil) out.emplace_back(min_price_ + li, level_volume(li));
            }
        } else {
            const std::int32_t n = static_cast<std::int32_t>(levels_.size());
            for (std::int32_t li = best_ask_; li >= 0 && li < n && static_cast<int>(out.size()) < levels; ++li) {
                if (levels_[li].head != kNil) out.emplace_back(min_price_ + li, level_volume(li));
            }
        }
        return out;
    }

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
    struct Level {
        std::uint32_t head = kNil;
        std::uint32_t tail = kNil;
    };

    Quantity level_volume(std::int32_t li) const {
        Quantity vol = 0;
        for (std::uint32_t ni = levels_[li].head; ni != kNil; ni = pool_[ni].next) {
            vol += pool_[ni].qty;
        }
        return vol;
    }

    Price max_price() const {
        return min_price_ + static_cast<Price>(levels_.size()) - 1;
    }
    std::int32_t index_of(Price px) const {
        return static_cast<std::int32_t>(px - min_price_);
    }
    bool in_domain(Price px) const {
        return px >= min_price_ && px <= max_price();
    }

    template <Side S, class OnFill>
    void add(Price price, Quantity qty, OrderId id, bool rest, OnFill&& on_fill) {
        if (!in_domain(price)) return;  // outside price band: reject
        Quantity remaining = qty;

        if constexpr (S == Side::Buy) {
            while (remaining > 0 && best_ask_ >= 0 &&
                   (min_price_ + best_ask_) <= price) {
                remaining = match_at(best_ask_, id, remaining, on_fill);
                if (levels_[best_ask_].head == kNil) advance_ask();
            }
        } else {
            while (remaining > 0 && best_bid_ >= 0 &&
                   (min_price_ + best_bid_) >= price) {
                remaining = match_at(best_bid_, id, remaining, on_fill);
                if (levels_[best_bid_].head == kNil) advance_bid();
            }
        }

        if (rest && remaining > 0) rest_order<S>(price, id, remaining);
    }

    template <class OnFill>
    Quantity match_at(std::int32_t li, OrderId taker, Quantity remaining, OnFill&& on_fill) {
        const Price px = min_price_ + li;
        Level& level = levels_[li];
        while (remaining > 0 && level.head != kNil) {
            const std::uint32_t ni = level.head;
            Node& node = pool_[ni];
            const Quantity traded = node.qty < remaining ? node.qty : remaining;
            on_fill(Fill{node.id, taker, px, traded});
            node.qty -= traded;
            remaining -= traded;
            if (node.qty == 0) {
                level.head = node.next;
                if (level.head == kNil) level.tail = kNil;
                else pool_[level.head].prev = kNil;
                release_node(ni);
            }
        }
        return remaining;
    }

    template <Side S>
    void rest_order(Price price, OrderId id, Quantity qty) {
        const std::int32_t li = index_of(price);
        const std::uint32_t ni = pool_.alloc();
        Node& node = pool_[ni];
        node.id = id;
        node.qty = qty;
        node.next = kNil;
        node.prev = levels_[li].tail;
        node.level = li;
        node.side = S;

        Level& level = levels_[li];
        if (level.tail != kNil) pool_[level.tail].next = ni;
        else level.head = ni;
        level.tail = ni;

        if (id >= id_to_node_.size()) id_to_node_.resize(id + 1, kNil);
        id_to_node_[id] = ni;
        ++live_;

        if constexpr (S == Side::Buy) {
            if (best_bid_ < 0 || li > best_bid_) best_bid_ = li;
        } else {
            if (best_ask_ < 0 || li < best_ask_) best_ask_ = li;
        }
    }

    // See NaiveBook::modify for the semantics; both engines must agree.
    template <class OnFill>
    void modify(const Command& cmd, OnFill&& on_fill) {
        if (cmd.id >= id_to_node_.size()) return;
        const std::uint32_t ni = id_to_node_[cmd.id];
        if (ni == kNil) return;
        Node& node = pool_[ni];
        const Price old_price = min_price_ + node.level;
        const Side side = node.side;

        if (cmd.price == old_price && cmd.qty > 0 && cmd.qty <= node.qty) {
            node.qty = cmd.qty;  // shrink in place, keep priority
            return;
        }

        cancel(cmd.id);
        if (cmd.qty == 0) return;
        if (side == Side::Buy)
            add<Side::Buy>(cmd.price, cmd.qty, cmd.id, /*rest=*/true, on_fill);
        else
            add<Side::Sell>(cmd.price, cmd.qty, cmd.id, /*rest=*/true, on_fill);
    }

    void cancel(OrderId id) {
        if (id >= id_to_node_.size()) return;
        const std::uint32_t ni = id_to_node_[id];
        if (ni == kNil) return;
        Node& node = pool_[ni];
        const std::int32_t li = node.level;
        Level& level = levels_[li];

        if (node.prev != kNil) pool_[node.prev].next = node.next;
        else level.head = node.next;
        if (node.next != kNil) pool_[node.next].prev = node.prev;
        else level.tail = node.prev;

        const Side side = node.side;
        release_node(ni);

        if (level.head == kNil) {
            if (side == Side::Buy && li == best_bid_) advance_bid();
            else if (side == Side::Sell && li == best_ask_) advance_ask();
        }
    }

    void release_node(std::uint32_t ni) {
        id_to_node_[pool_[ni].id] = kNil;
        pool_.free(ni);
        --live_;
    }

    // Move the best-ask cursor up to the next occupied level, or -1 if none.
    void advance_ask() {
        for (std::int32_t li = best_ask_ + 1; li < static_cast<std::int32_t>(levels_.size()); ++li) {
            if (levels_[li].head != kNil) { best_ask_ = li; return; }
        }
        best_ask_ = -1;
    }
    // Move the best-bid cursor down to the next occupied level, or -1 if none.
    void advance_bid() {
        for (std::int32_t li = best_bid_ - 1; li >= 0; --li) {
            if (levels_[li].head != kNil) { best_bid_ = li; return; }
        }
        best_bid_ = -1;
    }

    Price min_price_;
    std::vector<Level> levels_;
    ObjectPool<Node> pool_;
    std::vector<std::uint32_t> id_to_node_;
    std::int32_t best_bid_ = -1;
    std::int32_t best_ask_ = -1;
    std::size_t live_ = 0;
};

}  // namespace lob
