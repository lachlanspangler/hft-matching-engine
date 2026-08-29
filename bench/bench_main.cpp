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
#include <vector>

#include "array_book.hpp"
#include "flow.hpp"
#include "latency_histogram.hpp"
#include "naive_book.hpp"
#include "order.hpp"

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

template <class Book>
void run_benchmark(const char* name, const std::vector<Command>& flow, std::size_t warmup) {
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
    std::printf("  fill checksum  : %llu\n\n", (unsigned long long)fill_checksum);
}

}  // namespace

int main(int argc, char** argv) {
    FlowConfig cfg;
    std::string engine = "naive";
    double warmup_frac = 0.1;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--n") == 0 && i + 1 < argc) {
            cfg.count = std::stoull(argv[++i]);
        } else if (std::strcmp(argv[i], "--engine") == 0 && i + 1 < argc) {
            engine = argv[++i];
        } else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
            warmup_frac = std::stod(argv[++i]);
        }
    }

    std::printf("generating %zu commands...\n", cfg.count);
    const std::vector<Command> flow = generate_flow(cfg);
    const std::size_t warmup = static_cast<std::size_t>(warmup_frac * flow.size());
    std::printf("timer overhead (p50 of paired now() calls): %llu ns\n\n",
                (unsigned long long)measure_timer_overhead());

    if (engine == "naive" || engine == "both") {
        run_benchmark<NaiveBook>("NaiveBook (std::map)", flow, warmup);
    }
    if (engine == "array" || engine == "both") {
        run_benchmark<ArrayBook>("ArrayBook (price ladder + pool)", flow, warmup);
    }
    if (engine != "naive" && engine != "array" && engine != "both") {
        std::printf("unknown engine '%s' (use naive|array|both)\n", engine.c_str());
        return 1;
    }
    return 0;
}
