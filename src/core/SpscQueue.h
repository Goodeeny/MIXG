// MIX.G — single-producer / single-consumer lock-free queue.
// Producer и consumer — ровно по одному потоку; любое число таких пар — отдельными экземплярами.
// Никаких блокировок и аллокаций: кольцо фиксируется в конструкторе.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>

namespace mixg {

template <typename T, uint32_t N>
class SpscQueue {
    static_assert((N & (N - 1)) == 0, "N must be a power of two");

public:
    SpscQueue() = default;
    SpscQueue(const SpscQueue&)            = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Producer: возвращает false, если очередь полна (элемент не записан).
    bool push(const T& v) noexcept {
        const uint32_t w   = write_.load(std::memory_order_relaxed);
        const uint32_t w1  = (w + 1) & (N - 1);
        if (w1 == read_.load(std::memory_order_acquire)) {
            return false; // full
        }
        slots_[w] = v;
        write_.store(w1, std::memory_order_release);
        return true;
    }

    // Consumer: возвращает false, если очередь пуста (v не тронут).
    bool pop(T& v) noexcept {
        const uint32_t r = read_.load(std::memory_order_relaxed);
        if (r == write_.load(std::memory_order_acquire)) {
            return false; // empty
        }
        v = slots_[r];
        read_.store((r + 1) & (N - 1), std::memory_order_release);
        return true;
    }

    bool empty() const noexcept {
        return read_.load(std::memory_order_acquire) == write_.load(std::memory_order_acquire);
    }

    uint32_t size() const noexcept {
        const uint32_t r = read_.load(std::memory_order_acquire);
        const uint32_t w = write_.load(std::memory_order_acquire);
        return (w - r) & (N - 1);
    }

    static constexpr uint32_t capacity() noexcept { return N - 1; }

private:
    alignas(64) std::atomic<uint32_t> write_{0};
    alignas(64) std::atomic<uint32_t> read_{0};
    alignas(64) T slots_[N];
};

} // namespace mixg
