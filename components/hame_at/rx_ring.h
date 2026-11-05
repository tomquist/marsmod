#pragma once

// Receive buffer between the UART interrupt (the only writer of head_) and the
// main loop (the only writer of tail_). The count is head_ - tail_, never a
// shared counter that both sides read-modify-write: LibreTiny's serial buffer
// (Arduino's RingBufferN) does that with `_numElems++` in the interrupt and
// `_numElems--` in the main loop, unprotected, so an interrupt between the
// main loop's load and store loses an increment. The count only ever drifts
// down, available() then reports too few bytes, and the newest bytes stay
// hidden until more arrive (after a night the MCU's commands came 48 bytes
// short and were completed by the next one, 10 s later).
//
// Plain C++, host-tested in tests/hame_at.

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace esphome::hame_at {

template<size_t N> class RxRing {
  static_assert(N > 0 && (N & (N - 1)) == 0, "size must be a power of two");

 public:
  /// Producer (interrupt) only. False and counted when full.
  bool push(uint8_t b) {
    const uint32_t h = this->head_;
    if (h - this->tail_ >= N) {
      this->dropped_ = this->dropped_ + 1;
      return false;
    }
    this->buf_[h & (N - 1)] = b;
    std::atomic_signal_fence(std::memory_order_release);  // the byte before the index
    this->head_ = h + 1;
    return true;
  }

  /// Consumer (main loop) only. Copies up to `max` bytes, returns how many.
  size_t pop(uint8_t *out, size_t max) {
    const uint32_t t = this->tail_;
    const uint32_t h = this->head_;
    std::atomic_signal_fence(std::memory_order_acquire);  // the index before the bytes
    size_t n = h - t;
    if (n > max)
      n = max;
    for (size_t i = 0; i < n; i++)
      out[i] = this->buf_[(t + i) & (N - 1)];
    std::atomic_signal_fence(std::memory_order_release);  // read before freeing the slots
    this->tail_ = t + static_cast<uint32_t>(n);
    return n;
  }

  size_t available() const { return this->head_ - this->tail_; }
  uint32_t dropped() const { return this->dropped_; }

 protected:
  uint8_t buf_[N];
  volatile uint32_t head_{0};
  volatile uint32_t tail_{0};
  volatile uint32_t dropped_{0};
};

}  // namespace esphome::hame_at
