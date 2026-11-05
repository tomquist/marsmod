// RxRing: the MCU's UART receive buffer, written by the UART interrupt and
// read by the main loop. Its count must never drift (LibreTiny's did: a lost
// increment hid the newest bytes until more arrived).

#include "rx_ring.h"
#include "test_util.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using esphome::hame_at::RxRing;

// Access to the indices, to start them just below the 32-bit wrap.
template<size_t N> class TestRing : public RxRing<N> {
 public:
  void set_indices(uint32_t v) {
    this->head_ = v;
    this->tail_ = v;
  }
};

static void test_basic() {
  RxRing<8> r;
  uint8_t out[16];
  EXPECT_EQ(r.available(), 0u);
  EXPECT_EQ(r.pop(out, sizeof(out)), 0u);
  for (uint8_t i = 0; i < 5; i++)
    EXPECT(r.push(i));
  EXPECT_EQ(r.available(), 5u);
  EXPECT_EQ(r.pop(out, 3), 3u);
  EXPECT(out[0] == 0 && out[1] == 1 && out[2] == 2);
  EXPECT_EQ(r.available(), 2u);
  // Across the end of the storage.
  for (uint8_t i = 5; i < 11; i++)
    EXPECT(r.push(i));
  EXPECT_EQ(r.available(), 8u);
  EXPECT_EQ(r.pop(out, sizeof(out)), 8u);
  for (uint8_t i = 0; i < 8; i++)
    EXPECT_EQ(out[i], static_cast<uint8_t>(3 + i));
}

static void test_full_drops_and_counts() {
  RxRing<4> r;
  for (uint8_t i = 0; i < 4; i++)
    EXPECT(r.push(i));
  EXPECT(!r.push(9));
  EXPECT(!r.push(9));
  EXPECT_EQ(r.dropped(), 2u);
  uint8_t out[8];
  EXPECT_EQ(r.pop(out, sizeof(out)), 4u);
  EXPECT(out[0] == 0 && out[3] == 3);  // the oldest bytes stay, the newest are dropped
  EXPECT(r.push(7));
}

static void test_index_wrap() {
  TestRing<16> r;
  r.set_indices(0xFFFFFFF8u);
  uint8_t out[32];
  for (int round = 0; round < 4; round++) {
    for (uint8_t i = 0; i < 10; i++)
      EXPECT(r.push(i));
    EXPECT_EQ(r.available(), 10u);
    EXPECT_EQ(r.pop(out, sizeof(out)), 10u);
    for (uint8_t i = 0; i < 10; i++)
      EXPECT_EQ(out[i], i);
  }
  EXPECT_EQ(r.available(), 0u);
}

// A producer and a consumer at full speed on two threads: every byte arrives
// once, in order, and the count ends at zero.
static void test_concurrent() {
  static RxRing<256> r;
  constexpr uint32_t TOTAL = 2000000;
  std::atomic<bool> go{false};
  std::thread producer([&]() {
    while (!go.load())
      ;
    for (uint32_t i = 0; i < TOTAL; i++) {
      while (!r.push(static_cast<uint8_t>(i * 7)))
        ;  // full: the consumer catches up (the real one drops; see above)
    }
  });
  go = true;
  uint8_t out[64];
  uint32_t got = 0;
  bool in_order = true;
  while (got < TOTAL) {
    size_t n = r.pop(out, sizeof(out));
    for (size_t i = 0; i < n; i++, got++)
      in_order &= out[i] == static_cast<uint8_t>(got * 7);
  }
  producer.join();
  EXPECT(in_order);
  EXPECT_EQ(got, TOTAL);
  EXPECT_EQ(r.available(), 0u);
}

int main() {
  test_basic();
  test_full_drops_and_counts();
  test_index_wrap();
  test_concurrent();
  if (g_failures) {
    printf("%d failure(s)\n", g_failures);
    return 1;
  }
  printf("ok\n");
  return 0;
}
