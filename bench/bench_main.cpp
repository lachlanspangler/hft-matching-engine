// Benchmark driver. Feeds a pre-generated synthetic order stream through a
// matching engine and reports throughput plus latency percentiles. Per-command
// latency is timed with steady_clock; the two now() calls add a fixed overhead
// that lands on every engine equally, so before/after comparisons stay honest
// (the overhead is reported so you can subtract it if you care about absolutes).

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "affinity.hpp"
#include "array_book.hpp"
#include "flow.hpp"
#include "latency_histogram.hpp"
#include "naive_book.hpp"
#include "order.hpp"
#include "spsc_ring.hpp"

using namespace lob;
using Clock = std::chrono::steady_clock;

namespace {

std::uint64_t now_ns() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

// Approximate the fixed cost of the two now() calls that bracket each command,
// so it can be reported alongside the results.
std::uint64_t measure_timer_overhead() {
    LatencyHistogram h;
    volatile std::uint64_t sink = 0;
    for (int i = 0; i < 1'000'000; ++i) {
        const std::uint64_t t0 = now_ns();
        const std::uint64_t t1 = now_ns();
        sink += t1;
        h.record(t1 - t0);
    }
    (void)sink;
    return h.percentile(0.50);
}

// Dump the histogram as latency_ns,count rows for plotting (see plot_latency.py).
void write_hist_csv(const std::string& path, const LatencyHistogram& hist) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        std::printf("  csv: could not open %s\n", path.c_str());
        return;
    }
    std::fprintf(f, "latency_ns,count\n");
    hist.for_each_bucket([&](std::uint64_t ns, std::uint64_t c) {
        std::fprintf(f, "%llu,%llu\n", (unsigned long long)ns, (unsigned long long)c);
    });
    if (hist.overflow_count()) {
        std::fprintf(f, "%llu,%llu\n", (unsigned long long)hist.range(),
                     (unsigned long long)hist.overflow_count());
    }
    std::fclose(f);
    std::printf("  wrote latency csv -> %s\n", path.c_str());
}

std::string csv_name_for(const std::string& base, const std::string& key) {
    if (base.empty()) return "";
    const auto dot = base.rfind(".csv");
    if (dot == std::string::npos) return base + "." + key + ".csv";
    return base.substr(0, dot) + "." + key + ".csv";
}

template <class Book>
void run_benchmark(const char* name, const std::string& key, const std::string& csv_base,
                   const std::vector<Command>& flow, std::size_t warmup) {
    Book book;
    LatencyHistogram hist;
    std::uint64_t fill_checksum = 0;
    auto on_fill = [&](const Fill& f) { fill_checksum += f.qty; };

    for (std::size_t i = 0; i < warmup && i < flow.size(); ++i) {
        book.process(flow[i], on_fill);
    }

    const std::uint64_t wall_start = now_ns();
    for (std::size_t i = warmup; i < flow.size(); ++i) {
        const std::uint64_t t0 = now_ns();
        book.process(flow[i], on_fill);
        const std::uint64_t t1 = now_ns();
        hist.record(t1 - t0);
    }
    const std::uint64_t wall_end = now_ns();

    const std::size_t timed = flow.size() - warmup;
    const double seconds = static_cast<double>(wall_end - wall_start) / 1e9;
    const double mops = static_cast<double>(timed) / seconds / 1e6;

    std::printf("== %s ==\n", name);
    std::printf("  ops timed      : %zu\n", timed);
    std::printf("  throughput     : %.2f M ops/s (%.1f ns/op wall)\n", mops,
                seconds * 1e9 / static_cast<double>(timed));
    std::printf("  latency  p50   : %llu ns\n", (unsigned long long)hist.percentile(0.50));
    std::printf("           p90   : %llu ns\n", (unsigned long long)hist.percentile(0.90));
    std::printf("           p99   : %llu ns\n", (unsigned long long)hist.percentile(0.99));
    std::printf("           p99.9 : %llu ns\n", (unsigned long long)hist.percentile(0.999));
    std::printf("           max   : %llu ns\n", (unsigned long long)hist.max());
    std::printf("           mean  : %.1f ns\n", hist.mean());

    const auto bb = book.best_bid();
    const auto ba = book.best_ask();
    std::printf("  book at end    : best bid %s / best ask %s, imbalance(5) %+.3f\n",
                bb ? std::to_string(*bb).c_str() : "-",
                ba ? std::to_string(*ba).c_str() : "-", book.imbalance(5));
    std::printf("  fill checksum  : %llu\n\n", (unsigned long long)fill_checksum);

    const std::string csv = csv_name_for(csv_base, key);
    if (!csv.empty()) write_hist_csv(csv, hist);
}

// Command tagged with the time it entered the queue, so the consumer can
// compute end-to-end tick-to-trade latency: enqueue -> dequeue -> matched.
struct Slot {
    Command cmd;
    std::uint64_t enqueue_ns;
};

// End-to-end mode: a producer thread streams orders into the lock-free ring and
// a separate consumer thread runs the matching engine. Latency is measured from
// the moment an order is enqueued to the moment it has been matched, so it
// includes the queue hop and cross-core cache-coherence cost -- the part a
// single-threaded microbenchmark hides.
//
// The producer is PACED to `rate` orders/sec. This matters: if you push as fast
// as possible, the ring saturates and you measure queue backlog (millions of
// ns), not latency. Injecting at a fixed rate below the consumer's capacity
// keeps the queue shallow so the histogram reflects real tick-to-trade cost.
// (Thread affinity is not pinned on macOS, so the tail also reflects the
// scheduler.)
void run_ring_benchmark(const std::vector<Command>& flow, std::size_t warmup, double rate, bool pin) {
    static SpscRing<Slot, (1u << 16)> ring;
    LatencyHistogram hist(1u << 20);  // 0..~1 ms at 1 ns resolution
    const std::size_t total = flow.size();
    const std::size_t timed = total - warmup;

    std::thread consumer([&] {
        if (pin) pin_thread(2);  // engine on its own core (Linux; no-op on macOS)
        ArrayBook book;
        std::uint64_t fill_checksum = 0;
        auto on_fill = [&](const Fill& f) { fill_checksum += f.qty; };
        std::size_t seen = 0;
        Slot slot;
        while (seen < total) {
            if (!ring.try_pop(slot)) continue;
            book.process(slot.cmd, on_fill);
            if (seen >= warmup) hist.record(now_ns() - slot.enqueue_ns);
            ++seen;
        }
        // Keep the checksum observable so the fill loop is not optimized away.
        std::printf("  fill checksum  : %llu\n", (unsigned long long)fill_checksum);
    });

    const bool producer_pinned = pin && pin_thread(3);  // feed on a separate core
    const double interval_ns = rate > 0 ? 1e9 / rate : 0.0;
    std::size_t occ_max = 0, occ_samples = 0;
    std::uint64_t occ_sum = 0;
    const std::uint64_t wall_start = now_ns();
    for (std::size_t i = 0; i < total; ++i) {
        if (interval_ns > 0) {
            const std::uint64_t due =
                wall_start + static_cast<std::uint64_t>(static_cast<double>(i) * interval_ns);
            while (now_ns() < due) { /* spin to the scheduled send time */ }
        }
        Slot slot{flow[i], now_ns()};
        while (!ring.try_push(slot)) { /* spin until the consumer drains a slot */ }
        // Sample queue depth periodically to keep the probe off the hot path.
        if ((i & 255) == 0) {
            const std::size_t occ = ring.approx_size();
            if (occ > occ_max) occ_max = occ;
            occ_sum += occ;
            ++occ_samples;
        }
    }
    consumer.join();
    const std::uint64_t wall_end = now_ns();

    const double seconds = static_cast<double>(wall_end - wall_start) / 1e9;
    const double mops = static_cast<double>(total) / seconds / 1e6;

    const double occ_mean =
        occ_samples ? static_cast<double>(occ_sum) / static_cast<double>(occ_samples) : 0.0;

    std::printf("== ArrayBook via lock-free SPSC ring (tick-to-trade) ==\n");
    std::printf("  ops timed      : %zu\n", timed);
    std::printf("  pinning        : %s (backend: %s)\n",
                pin ? (producer_pinned ? "requested, applied" : "requested, unsupported") : "off",
                affinity_backend());
    std::printf("  offered rate   : %.2f M ops/s\n", rate / 1e6);
    std::printf("  achieved rate  : %.2f M ops/s\n", mops);
    std::printf("  ring occupancy : mean %.1f / max %zu of %zu (%.0f%% peak)\n", occ_mean,
                occ_max, ring.capacity(),
                100.0 * static_cast<double>(occ_max) / static_cast<double>(ring.capacity()));
    std::printf("  latency  p50   : %llu ns\n", (unsigned long long)hist.percentile(0.50));
    std::printf("           p90   : %llu ns\n", (unsigned long long)hist.percentile(0.90));
    std::printf("           p99   : %llu ns\n", (unsigned long long)hist.percentile(0.99));
    std::printf("           p99.9 : %llu ns\n", (unsigned long long)hist.percentile(0.999));
    std::printf("           max   : %llu ns\n", (unsigned long long)hist.max());
    std::printf("           mean  : %.1f ns\n\n", hist.mean());
}

}  // namespace

int main(int argc, char** argv) {
    FlowConfig cfg;
    std::string engine = "naive";
    std::string mode = "single";
    std::string flow_kind = "uniform";
    std::string csv_base;
    bool pin = false;
    double warmup_frac = 0.1;
    double rate = 5e6;  // ring-mode offered load (orders/sec)

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--n") == 0 && i + 1 < argc) {
            cfg.count = std::stoull(argv[++i]);
        } else if (std::strcmp(argv[i], "--engine") == 0 && i + 1 < argc) {
            engine = argv[++i];
        } else if (std::strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            mode = argv[++i];  // single (default) | ring
        } else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
            warmup_frac = std::stod(argv[++i]);
        } else if (std::strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            rate = std::stod(argv[++i]);
        } else if (std::strcmp(argv[i], "--flow") == 0 && i + 1 < argc) {
            flow_kind = argv[++i];  // uniform (default) | bursty
        } else if (std::strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            csv_base = argv[++i];  // write per-engine latency histogram to this path
        } else if (std::strcmp(argv[i], "--pin") == 0) {
            pin = true;  // pin producer/consumer to dedicated cores (Linux)
        }
    }

    std::printf("generating %zu %s commands...\n", cfg.count, flow_kind.c_str());
    const std::vector<Command> flow =
        flow_kind == "bursty" ? generate_bursty_flow(cfg) : generate_flow(cfg);
    const std::size_t warmup = static_cast<std::size_t>(warmup_frac * flow.size());
    std::printf("timer overhead (p50 of paired now() calls): %llu ns\n\n",
                (unsigned long long)measure_timer_overhead());

    if (mode == "ring") {
        run_ring_benchmark(flow, warmup, rate, pin);
        return 0;
    }

    if (engine == "naive" || engine == "both") {
        run_benchmark<NaiveBook>("NaiveBook (std::map)", "naive", csv_base, flow, warmup);
    }
    if (engine == "array" || engine == "both") {
        run_benchmark<ArrayBook>("ArrayBook (price ladder + pool)", "array", csv_base, flow, warmup);
    }
    if (engine != "naive" && engine != "array" && engine != "both") {
        std::printf("unknown engine '%s' (use naive|array|both)\n", engine.c_str());
        return 1;
    }
    return 0;
}
