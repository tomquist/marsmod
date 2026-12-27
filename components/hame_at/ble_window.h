#pragma once

#include <cstdint>

namespace esphome::hame_at {

/// Whether Bluetooth may be available: always, or only for some time after a
/// start and after a phone was connected.
class BleWindow {
 public:
  void set_length(uint32_t ms) { this->length_ = ms; }
  /// Closes at once, except before the first start().
  void set_always(bool always) {
    if (this->always_ && !always)
      this->open_ = !this->started_;
    this->always_ = always;
  }
  bool always() const { return this->always_; }
  /// The device set Bluetooth up. Counts once per start of the device or the
  /// module: a device may do so at any time, e.g. after each connection.
  void start(uint32_t now) {
    if (this->started_)
      return;
    this->started_ = this->open_ = true;
    this->since_ = now;
  }
  void restart() { this->started_ = false; }
  /// `needed`: there is no Wi-Fi configured, and no other way to set it up.
  bool open(uint32_t now, bool connected, bool needed) {
    if (connected || needed) {
      this->since_ = now;
      if (needed)
        this->open_ = true;
    } else if (this->started_ && now - this->since_ >= this->length_) {
      this->open_ = false;
    }
    return this->always_ || this->open_;
  }

 protected:
  uint32_t length_{120000};
  uint32_t since_{0};
  bool always_{true};
  bool started_{false};
  bool open_{true};
};

}  // namespace esphome::hame_at
