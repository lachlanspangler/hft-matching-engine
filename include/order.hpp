#pragma once

#include <cstdint>

namespace lob {

// Fixed-point price expressed in integer ticks. Keeping prices as integers
// avoids floating-point comparison hazards on the hot path and lets the
// optimized book index price levels directly into a contiguous array.
using Price = std::int32_t;
using Quantity = std::uint32_t;
using OrderId = std::uint64_t;
using Timestamp = std::uint64_t;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

enum class OpType : std::uint8_t {
    Add,     // resting limit order
    Cancel,  // cancel by order id
    Market,  // marketable order that sweeps the opposite side
    Modify,  // cancel/replace a resting order (price = new price, qty = new qty)
};

// A single inbound instruction to the matching engine. This is intentionally a
// small, trivially-copyable POD so it can travel through the SPSC ring buffer
// without allocation or indirection.
struct Command {
    OpType type;
    Side side;
    Price price;      // limit price for Add; unused for Market
    Quantity qty;     // size for Add / Market
    OrderId id;       // id for Add / Cancel
};

// Emitted whenever an incoming order trades against resting liquidity. The
// resting order is always the maker; the incoming order is the taker.
struct Fill {
    OrderId maker_id;
    OrderId taker_id;
    Price price;
    Quantity qty;
};

}  // namespace lob
