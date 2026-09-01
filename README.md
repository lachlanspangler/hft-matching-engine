# hft-matching-engine

A low-latency limit-order-book **matching engine** in C++20, built as a
performance study. The point of this repo is not that it matches orders,
plenty of engines do but how fast it does so and why, measured with a
proper latency harness reporting p50 / p99 / p99.9 tail latency and throughput.

## What's here

- **Price-time (FIFO) matching engine** with limit / market / cancel orders.
- **Two implementations** so the optimizations are measurable, not asserted:
  - a straightforward `std::map`-based book (the baseline), and
  - a cache-friendly book using a contiguous price ladder and an intrusive
    free-list allocator (the optimized version).
- A **lock-free SPSC ring buffer** for order ingestion, so the harness can
  measure end-to-end *tick-to-trade* latency across a producer/consumer split.
- A **latency histogram** and benchmark driver that report throughput and tail
  percentiles over deterministic synthetic order flow.

## Building

```bash
cmake -S . -B build
cmake --build build
```

Requires a C++20 compiler. The release build uses `-O3 -march=native`.

Run the pieces:

```bash
./build/test_book && ./build/test_ring            # correctness
./build/bench --n 5000000 --engine both           # throughput + latency
./build/bench --n 5000000 --mode ring --rate 5e6  # tick-to-trade
./build/bench --n 3000000 --engine array --flow bursty
./build/twap_demo                                 # execution: shortfall vs. dumping
```

## Layout

```
include/
  order.hpp             # POD command / fill types, integer-tick prices
  naive_book.hpp        # baseline std::map matching engine
  array_book.hpp        # cache-friendly price-ladder engine (optimized)
  pool.hpp              # intrusive free-list order-node allocator
  spsc_ring.hpp         # lock-free single-producer/single-consumer queue
  latency_histogram.hpp # fixed-bucket ns histogram (p50/p99/p99.9)
bench/                  # order-flow generator + benchmark driver
tests/                  # matching-correctness tests
```

See [BENCHMARKS.md](BENCHMARKS.md) for measured results and the before/after
of each optimization.
