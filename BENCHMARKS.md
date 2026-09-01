# Benchmarks

The engine is the excuse; this is the point. Two implementations of the same
matching semantics are measured against identical synthetic order flow, and the
optimized one is justified by numbers rather than adjectives.

## Setup

| | |
|---|---|
| CPU | Apple M4 Pro (14 cores) |
| OS | macOS 26.5 |
| Compiler | Apple clang 21, `-O3 -march=native`, C++20 |
| Workload | 5,000,000 commands, ~70% add / ~20% cancel / ~10% marketable, limit prices within ±50 ticks of a fixed mid |
| Warmup | first 10% of the stream, untimed |
| Timing | `std::chrono::steady_clock` around each command |

Reproduce:

```bash
cmake -S . -B build && cmake --build build
./build/bench --n 5000000 --engine both     # single-thread throughput + latency
./build/bench --n 5000000 --mode ring --rate 5000000   # end-to-end tick-to-trade
```

### Two honesty notes on methodology

1. **Clock resolution.** On Apple Silicon the timer ticks at ~41.7 ns, so the
   per-command histogram is quantized to multiples of ~42 ns — a p50 of `0`
   means "below one clock tick," not "free." For single-threaded latency the
   trustworthy figure is therefore the **amortized ns/op from wall time** over
   millions of ops, which the clock resolution does not affect. Percentiles are
   still useful for *shape* (especially the tail) and are reported as-is.
2. **No thread pinning.** macOS does not expose easy core affinity, so the
   tick-to-trade tail (p99.9+) includes OS scheduler jitter, not just the
   engine. On a pinned Linux box that tail would tighten considerably.

## Single-threaded: baseline vs optimized

Representative run (numbers move a few percent between runs):

| Metric | NaiveBook (`std::map`) | ArrayBook (ladder + pool) | Change |
|---|--:|--:|--:|
| Throughput | 13.2 M ops/s | 27.7 M ops/s | **2.1× faster** |
| ns/op (wall, amortized) | 75.9 ns | 36.1 ns | **2.1× lower** |
| Mean latency | 61.4 ns | 21.6 ns | 2.8× lower |
| p99 | ~292 ns | ~125 ns | lower |
| p99.9 | ~625 ns | ~250 ns | lower |
| **Max (worst case)** | **2.12 ms** | **0.59 ms** | **3.6× lower** |

Both engines emit an identical fill checksum (`89153783`) over the run, so this
is a fair comparison of the same matching behavior — not one engine cutting a
corner.

The headline is throughput, but the **tail** is the more interesting result:
the baseline's 2 ms worst case comes from `std::map` node allocations and
rehash/rebalance stalls landing on unlucky commands. Removing per-order
allocation is what pulls the max down.

## End-to-end tick-to-trade (lock-free ring)

Producer thread → SPSC ring → consumer thread running `ArrayBook`, latency
measured from enqueue to matched, paced at 5 M orders/s (below saturation):

| Metric | Value |
|---|--:|
| p50 | ~84 ns |
| p90 | ~167 ns |
| p99 | ~0.9 µs |
| p99.9 | ~0.5 ms *(scheduler, see note 2)* |
| mean | ~1.5 µs |

p50/p90 (~84–167 ns) are the real cost of the cross-core hop: enqueue, cache-line
transfer to the other core, dequeue, match. The p99.9 blow-up is the unpinned
macOS scheduler descheduling a thread, not the queue.

**Why pacing matters (a bug I hit and fixed):** the first version pushed as fast
as possible and reported a 4.2 ms p50. That was not latency — it was queue
backlog, because the producer outran the consumer and every order sat in a full
ring. Measuring latency requires offering load *below* the consumer's capacity;
otherwise you measure the queue, not the engine. See the comment in
`run_ring_benchmark`.

## Uniform vs. bursty flow

Uniform flow understates the tail. The `--flow bursty` generator injects
periodic runs of oversized marketable orders that sweep several levels at once —
which is where real latency tails come from. Same engine, 3M ops:

| | Uniform | Bursty |
|---|--:|--:|
| mean | ~20 ns | ~32 ns |
| p99 | ~83 ns | ~84 ns |
| **p99.9** | ~208 ns | **~2.6 µs** |

The median barely moves; the tail blows out ~12×. That gap is the honest story —
an engine's typical latency is easy, its behavior under a burst is what matters.

```bash
./build/bench --n 3000000 --engine array --flow bursty
```

## What changed, and why it's faster

Every optimization maps to a specific cost removed from the hot path:

1. **`std::map` → contiguous price ladder.** Levels live in one array indexed by
   `price - min_price`. Finding a level is a subtract-and-load instead of a
   red-black-tree walk, and adjacent levels are cache-local. This is the bulk of
   the throughput win.
2. **Per-order `new`/`delete` → intrusive free-list pool.** Order nodes are
   pooled and recycled; after warmup the hot path allocates nothing. This is
   what collapses the **tail** — no allocator calls, no page-fault stalls.
3. **Pointers → 32-bit pool indices.** Intrusive list links are `uint32`
   indices, not 64-bit pointers: half the link footprint, and they survive
   pool-vector reallocation.
4. **Hash-map cancel → flat `id → node` vector.** Order ids are dense, so cancel
   is two array loads instead of a hash probe and its cache misses.
5. **SPSC ring design.** Head and tail indices sit on separate 128-byte cache
   lines (no false sharing), and each side caches the other's index to avoid
   re-reading a contended atomic on the steady-state path.

## Thread affinity

`--pin` (ring mode) pins the feed and engine threads to dedicated cores via
`pthread_setaffinity_np`. On macOS there is no supported per-thread affinity API,
so it is a no-op and the benchmark says so (`pinning: requested, unsupported`).
The reason it matters is entirely in the tail: an unpinned thread can be migrated
or descheduled mid-hot-path, which is what produces the p99.9 spikes above. On a
Linux box with `isolcpus`/`SCHED_FIFO` and pinning on, that tail tightens toward
the p50/p90 hop cost instead of the scheduler's whims.

## Honest limitations

- Synthetic flow, single instrument, fixed price band — not a market replay.
- `-march=native`: tuned to this host, not a portable binary.
- Latencies are wall-clock on a laptop under a normal OS; treat them as relative
  (before/after) evidence, not absolute production numbers.
- The ladder trades memory for speed: it allocates every price level in the
  domain up front, which is fine for a bounded band and wrong for an unbounded
  price space.
