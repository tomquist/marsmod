#pragma once

// A byte prefix of up to 8 bytes with wildcards, for recognising BLE writes.
// Byte i sits in bits 8i..8i+7, so codegen passes plain integers. Plain C++,
// host-tested in tests/hame_device.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace esphome::hame_device {

struct BytePattern {
  uint64_t bytes;
  uint64_t mask;  // 0x00 bytes match anything
  uint8_t len;

  /// True if `data` starts with the pattern.
  bool matches(const std::vector<uint8_t> &data) const {
    if (data.size() < this->len)
      return false;
    for (size_t i = 0; i < this->len; i++) {
      const uint8_t m = this->mask >> (8 * i);
      if (((data[i] ^ static_cast<uint8_t>(this->bytes >> (8 * i))) & m) != 0)
        return false;
    }
    return true;
  }
};

}  // namespace esphome::hame_device
