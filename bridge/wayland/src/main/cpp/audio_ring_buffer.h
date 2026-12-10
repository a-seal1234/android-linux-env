#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace alw {

/**
 * Single-producer/single-consumer lock-free ring of int16 PCM frames.
 *
 * Producer: the PulseAudio protocol thread (audio_bridge.cpp serverLoop).
 * Consumer: the AAudio data callback (real-time audio thread).
 *
 * The ring stores frames in the AAudio output format (S16LE, stereo, 48 kHz).
 * Capacity is rounded up to a power of two so indices can be masked.
 *
 * Write/read return the number of frames actually moved. A full ring makes the
 * producer push 0 frames instead of dropping audio; the caller applies
 * back-pressure (PulseAudio REQUEST credits) so the client pauses rather than
 * us losing samples. An empty ring makes the callback return 0 frames; the
 * callback pads silence and increments the starvation counter (never a hidden
 * drop).
 */
class AudioRingBuffer {
public:
    explicit AudioRingBuffer(size_t capacityFrames)
        : capacity_(roundUpPowerOfTwo(capacityFrames)),
          mask_(capacity_ - 1),
          buffer_(capacity_) {}

    // Producer side. Returns frames written (0 when full).
    size_t write(const int16_t* data, size_t frames) {
        if (data == nullptr || frames == 0) return 0;
        const size_t writePos = writePos_.load(std::memory_order_relaxed);
        const size_t readPos = readPos_.load(std::memory_order_acquire);
        size_t free = capacity_ - (writePos - readPos);
        if (free > frames) free = frames;
        if (free == 0) return 0;

        const size_t first = capacity_ - (writePos & mask_);
        const size_t n1 = (first < free) ? first : free;
        std::memcpy(buffer_.data() + (writePos & mask_), data, n1 * sizeof(int16_t));
        if (n1 < free) {
            std::memcpy(buffer_.data(), data + n1, (free - n1) * sizeof(int16_t));
        }
        writePos_.store(writePos + free, std::memory_order_release);
        return free;
    }

    // Consumer side. Returns frames read (0 when empty).
    size_t read(int16_t* data, size_t frames) {
        if (data == nullptr || frames == 0) return 0;
        const size_t readPos = readPos_.load(std::memory_order_relaxed);
        const size_t writePos = writePos_.load(std::memory_order_acquire);
        size_t available = writePos - readPos;
        if (available > frames) available = frames;
        if (available == 0) return 0;

        const size_t first = capacity_ - (readPos & mask_);
        const size_t n1 = (first < available) ? first : available;
        std::memcpy(data, buffer_.data() + (readPos & mask_), n1 * sizeof(int16_t));
        if (n1 < available) {
            std::memcpy(data + n1, buffer_.data(), (available - n1) * sizeof(int16_t));
        }
        readPos_.store(readPos + available, std::memory_order_release);
        return available;
    }

    size_t available() const {
        const size_t writePos = writePos_.load(std::memory_order_acquire);
        const size_t readPos = readPos_.load(std::memory_order_acquire);
        return writePos - readPos;
    }

    size_t freeFrames() const {
        return capacity_ - available();
    }

    size_t capacity() const { return capacity_; }

    void reset() {
        // Only call when no producer/consumer is active (stream restart).
        writePos_.store(0, std::memory_order_relaxed);
        readPos_.store(0, std::memory_order_relaxed);
    }

private:
    static size_t roundUpPowerOfTwo(size_t value) {
        size_t n = 1;
        while (n < value) n <<= 1;
        return n;
    }

    size_t capacity_{0};
    size_t mask_{0};
    std::vector<int16_t> buffer_;
    std::atomic<size_t> writePos_{0};
    std::atomic<size_t> readPos_{0};
};

} // namespace alw