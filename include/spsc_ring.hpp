#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace lob {

// Bounded lock-free single-producer / single-consumer queue. One thread (the
// feed handler) pushes; one thread (the matching engine) pops. No locks, no
// CAS -- just acquire/release on two indices.
//
// Two details do most of the work:
//   * head_ and tail_ sit on separate cache lines so the producer and consumer
//     never contend on the same line (avoids false sharing).
//   * each side caches the other's index and only re-reads the shared atomic
//     when its local copy says the queue looks full/empty, which cuts
//     cross-core coherence traffic on the steady-state path.
template <class T, std::size_t Capacity>
class SpscRing {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
    static constexpr std::size_t kMask = Capacity - 1;
    static constexpr std::size_t kLine = 128;  // Apple Silicon cache line

public:
    bool try_push(const T& value) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t next = (tail + 1) & kMask;
        if (next == head_cache_) {
            head_cache_ = head_.load(std::memory_order_acquire);
            if (next == head_cache_) return false;  // full
        }
        buffer_[tail] = value;
        tail_.store(next, std::memory_order_release);
        return true;
    }

    // Usable capacity (one slot is reserved to distinguish full from empty).
    static constexpr std::size_t capacity() { return Capacity - 1; }

    // Approximate number of queued items. Reads both indices relaxed, so it is a
    // sampling metric (may be off by one under concurrent push/pop), not a
    // synchronization point. Cheap enough to poll for a backpressure gauge.
    std::size_t approx_size() const {
        const std::size_t t = tail_.load(std::memory_order_relaxed);
        const std::size_t h = head_.load(std::memory_order_relaxed);
        return (t - h) & kMask;
    }

    bool try_pop(T& out) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_cache_) {
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (head == tail_cache_) return false;  // empty
        }
        out = buffer_[head];
        head_.store((head + 1) & kMask, std::memory_order_release);
        return true;
    }

private:
    alignas(kLine) std::atomic<std::size_t> head_{0};
    alignas(kLine) std::atomic<std::size_t> tail_{0};
    alignas(kLine) std::size_t head_cache_{0};  // producer's view of head_
    std::size_t tail_cache_{0};                 // consumer's view of tail_
    alignas(kLine) std::array<T, Capacity> buffer_{};
};

}  // namespace lob
