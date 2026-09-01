// SPSC ring buffer tests: FIFO ordering in the single-threaded case, and a
// no-loss / no-dup check across a real producer and consumer thread.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "spsc_ring.hpp"

using namespace lob;

static int g_failures = 0;
#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++g_failures;                                           \
        }                                                           \
    } while (0)

int main() {
    std::printf("[SpscRing] single-threaded FIFO + full/empty\n");
    {
        SpscRing<int, 4> ring;  // usable capacity is 3 (one slot reserved)
        int out = 0;
        CHECK(ring.capacity() == 3);
        CHECK(ring.approx_size() == 0);
        CHECK(!ring.try_pop(out));  // empty
        CHECK(ring.try_push(1));
        CHECK(ring.try_push(2));
        CHECK(ring.try_push(3));
        CHECK(ring.approx_size() == 3);
        CHECK(!ring.try_push(4));  // full
        CHECK(ring.try_pop(out) && out == 1);
        CHECK(ring.try_pop(out) && out == 2);
        CHECK(ring.try_push(5));
        CHECK(ring.try_pop(out) && out == 3);
        CHECK(ring.try_pop(out) && out == 5);
        CHECK(!ring.try_pop(out));
    }

    std::printf("[SpscRing] threaded producer/consumer, no loss\n");
    {
        constexpr std::uint64_t N = 2'000'000;
        SpscRing<std::uint64_t, 1024> ring;
        std::uint64_t consumed_sum = 0;
        std::uint64_t consumed_count = 0;

        std::thread consumer([&] {
            std::uint64_t v = 0;
            while (consumed_count < N) {
                if (ring.try_pop(v)) {
                    consumed_sum += v;
                    ++consumed_count;
                }
            }
        });

        std::uint64_t produced_sum = 0;
        for (std::uint64_t i = 1; i <= N; ++i) {
            while (!ring.try_push(i)) { /* spin until the consumer drains */ }
            produced_sum += i;
        }
        consumer.join();

        CHECK(consumed_count == N);
        CHECK(consumed_sum == produced_sum);
        CHECK(consumed_sum == N * (N + 1) / 2);
    }

    if (g_failures == 0) {
        std::printf("\nAll checks passed.\n");
        return 0;
    }
    std::printf("\n%d check(s) failed.\n", g_failures);
    return 1;
}
