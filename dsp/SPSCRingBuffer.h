// SPSCRingBuffer.h — lock-free single-producer/single-consumer float ring.
//
// Used to move pre-DSP input audio from the real-time thread to the message
// thread (spectrum analyzer / metering) without any locks or allocation.
// Capacity is rounded up to a power of two so wraparound is a bit mask.
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>

namespace neon::accent::dsp {

class SPSCRingBuffer {
public:
    explicit SPSCRingBuffer(std::size_t capacity) noexcept {
        std::size_t power = 1;
        while (power < (capacity == 0 ? 1 : capacity))
            power <<= 1;
        capacity_ = power;
        mask_ = capacity_ - 1;
        data_.reset(new float[capacity_]);
    }

    SPSCRingBuffer(const SPSCRingBuffer&) = delete;
    SPSCRingBuffer& operator=(const SPSCRingBuffer&) = delete;

    void reset() noexcept {
        fill_.store(0, std::memory_order_relaxed);
        writePos_.store(0, std::memory_order_relaxed);
        readPos_.store(0, std::memory_order_relaxed);
        dropped_.store(0, std::memory_order_relaxed);
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    /// Producer (audio thread). Silently drops the overflow tail and counts it.
    void write(const float* src, std::size_t n) noexcept {
        const std::size_t fill = fill_.load(std::memory_order_acquire);
        const std::size_t freeSpace = capacity_ - fill;
        if (n > freeSpace) {
            dropped_.fetch_add(n - freeSpace, std::memory_order_relaxed);
            n = freeSpace;
        }
        if (n == 0)
            return;

        auto w = writePos_.load(std::memory_order_relaxed);
        for (std::size_t i = 0; i < n; ++i) {
            data_[(w + i) & mask_] = src[i];
        }
        w = (w + n) & mask_;
        writePos_.store(w, std::memory_order_relaxed);
        // The consumer may have drained samples since the availability check.
        fill_.fetch_add(n, std::memory_order_release);
    }

    /// Consumer (message thread). Returns the number of floats actually read.
    std::size_t read(float* dst, std::size_t max) noexcept {
        const std::size_t fill = fill_.load(std::memory_order_acquire);
        std::size_t n = (max < fill) ? max : fill;
        if (n == 0)
            return 0;

        auto r = readPos_.load(std::memory_order_relaxed);
        for (std::size_t i = 0; i < n; ++i) {
            dst[i] = data_[(r + i) & mask_];
        }
        r = (r + n) & mask_;
        readPos_.store(r, std::memory_order_relaxed);
        fill_.fetch_sub(n, std::memory_order_release);
        return n;
    }

    /// How many floats are currently buffered (message-thread estimate).
    [[nodiscard]] std::size_t available() const noexcept {
        return fill_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::size_t dropped() const noexcept {
        return dropped_.load(std::memory_order_relaxed);
    }

private:
    std::size_t capacity_ = 0;
    std::size_t mask_ = 0;
    std::unique_ptr<float[]> data_;
    std::atomic<std::size_t> writePos_{0};
    std::atomic<std::size_t> readPos_{0};
    std::atomic<std::size_t> fill_{0};
    std::atomic<std::size_t> dropped_{0};
};

} // namespace neon::accent::dsp

namespace accent {
    namespace dsp = neon::accent::dsp;
}
