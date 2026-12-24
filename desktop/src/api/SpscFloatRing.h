#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <vector>

// Lock-free single-producer/single-consumer float ring buffer for the
// phone audio path. The audio callback is the consumer of the input ring
// and the producer of the output ring; network threads are the opposite
// sides. No mutexes or allocations in the callback: storage is fixed at
// construction, push/pop are memcpy-sized operations on atomics only.
// Excess samples are dropped (counted), never blocked on.
class SpscFloatRing {
public:
    static constexpr std::size_t kCapacity = 1u << 16;  // floats

    SpscFloatRing() : buf_(kCapacity) {}

    SpscFloatRing(const SpscFloatRing&) = delete;
    SpscFloatRing& operator=(const SpscFloatRing&) = delete;

    std::size_t availableRead() const {
        const std::size_t head = head_.load(std::memory_order_acquire);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        return tail - head;
    }
    std::size_t availableWrite() const { return kCapacity - availableRead(); }

    // Producer side. Returns samples actually written.
    std::size_t write(const float* src, std::size_t n) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t head = head_.load(std::memory_order_acquire);
        const std::size_t avail = kCapacity - (tail - head);
        const std::size_t count = (std::min)(n, avail);
        if (count == 0) {
            dropped_.fetch_add(n, std::memory_order_relaxed);
            return 0;
        }
        const std::size_t pos = tail & (kCapacity - 1);
        const std::size_t first = (std::min)(count, kCapacity - pos);
        std::copy_n(src, first, buf_.data() + pos);
        if (count > first) std::copy_n(src + first, count - first, buf_.data());
        tail_.store(tail + count, std::memory_order_release);
        if (count < n) dropped_.fetch_add(n - count, std::memory_order_relaxed);
        return count;
    }

    // Consumer side. Returns samples actually read.
    std::size_t read(float* dst, std::size_t n) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t avail = tail - head;
        const std::size_t count = (std::min)(n, avail);
        if (count == 0) return 0;
        const std::size_t pos = head & (kCapacity - 1);
        const std::size_t first = (std::min)(count, kCapacity - pos);
        std::copy_n(buf_.data() + pos, first, dst);
        if (count > first) std::copy_n(buf_.data(), count - first, dst + first);
        head_.store(head + count, std::memory_order_release);
        return count;
    }

    // Interleaved stereo convenience used by the audio callback/network.
    // Reads up to `frames` stereo frames; missing frames stay zeroed by
    // the caller. Returns frames read.
    std::size_t readStereo(float* dstInterleaved, std::size_t frames) {
        return read(dstInterleaved, frames * 2) / 2;
    }
    std::size_t writeStereo(const float* srcInterleaved, std::size_t frames) {
        return write(srcInterleaved, frames * 2) / 2;
    }

    void clear() {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        head_.store(tail, std::memory_order_release);
    }

    unsigned long long dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::vector<float> buf_;
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
    std::atomic<unsigned long long> dropped_{0};
};
