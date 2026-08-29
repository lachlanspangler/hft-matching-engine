#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

constexpr std::uint32_t kNil = 0xFFFFFFFFu;

// Slab allocator that hands out stable uint32 indices instead of pointers.
// Freed slots are recycled from a small stack, so after a brief warmup the hot
// path performs zero heap allocations -- the single biggest source of tail
// latency in the std::map baseline. Storing objects contiguously in one vector
// also keeps resting orders cache-local; using indices rather than pointers
// halves node link size (4 bytes vs 8) and survives vector reallocation.
template <class T>
class ObjectPool {
public:
    explicit ObjectPool(std::size_t reserve = 0) {
        slots_.reserve(reserve);
        free_.reserve(reserve / 8 + 1);
    }

    std::uint32_t alloc() {
        if (!free_.empty()) {
            const std::uint32_t idx = free_.back();
            free_.pop_back();
            return idx;
        }
        slots_.emplace_back();
        return static_cast<std::uint32_t>(slots_.size() - 1);
    }

    void free(std::uint32_t idx) { free_.push_back(idx); }

    T& operator[](std::uint32_t idx) { return slots_[idx]; }
    const T& operator[](std::uint32_t idx) const { return slots_[idx]; }

    std::size_t capacity() const { return slots_.size(); }

private:
    std::vector<T> slots_;
    std::vector<std::uint32_t> free_;
};

}  // namespace lob
