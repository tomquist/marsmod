// BytePattern: recognises the app's BLE queries, so that only changes
// trigger a refresh poll.

#include "byte_pattern.h"
#include "test_util.h"

using esphome::hame_device::BytePattern;

int main() {
  // "73..2303": the runtime-info query, any length byte.
  BytePattern runtime{0x03230073u, 0xFFFF00FFu, 4};
  EXPECT(runtime.matches({0x73, 0x06, 0x23, 0x03, 0x01, 0x54}));
  EXPECT(runtime.matches({0x73, 0x05, 0x23, 0x03}));
  EXPECT(!runtime.matches({0x73, 0x06, 0x23, 0x0B, 0x50, 0x2F}));  // set DOD: a change
  EXPECT(!runtime.matches({0x73, 0x06, 0x23}));                    // too short
  EXPECT(!runtime.matches({}));
  BytePattern any{0, 0, 0};
  EXPECT(any.matches({}));
  EXPECT(any.matches({0x01}));
  // All 8 bytes, the last one checked too.
  BytePattern full{0x0807060504030201ull, ~0ull, 8};
  EXPECT(full.matches({1, 2, 3, 4, 5, 6, 7, 8, 9}));
  EXPECT(!full.matches({1, 2, 3, 4, 5, 6, 7, 9}));
  if (g_failures) {
    printf("%d failure(s)\n", g_failures);
    return 1;
  }
  printf("ok\n");
  return 0;
}
