#include "ble_window.h"
#include "test_util.h"

using esphome::hame_at::BleWindow;

int main() {
  BleWindow w;
  w.start(1000);
  EXPECT(w.open(10000000, false, false));  // always, unless asked otherwise

  // Set before the start: open for the time after it, whenever that is.
  BleWindow b;
  b.set_always(false);
  EXPECT(b.open(50000, false, false));
  b.start(60000);
  EXPECT(b.open(179000, false, false));
  EXPECT(!b.open(180000, false, false));
  b.start(190000);  // sets it up again: no new window
  EXPECT(!b.open(190000, false, false));
  b.restart();  // the device restarted
  b.start(200000);
  EXPECT(b.open(200000, false, false));
  // Not while a phone is connected, and it may come back.
  EXPECT(b.open(400000, true, false));
  EXPECT(b.open(510000, false, false));
  EXPECT(!b.open(520000, false, false));
  // Without a network it is the only way to set one up.
  EXPECT(b.open(600000, false, true));
  EXPECT(b.open(610000, false, false));
  EXPECT(!b.open(720000, false, false));

  // Switched on and off while running.
  b.set_always(true);
  EXPECT(b.open(730000, false, false));
  b.set_always(false);
  EXPECT(!b.open(730001, false, false));
  // Also with a phone connected, which is then disconnected.
  b.set_always(true);
  EXPECT(b.open(740000, true, false));
  b.set_always(false);
  EXPECT(!b.open(740001, true, false));

  // The clock wraps after 49 days.
  BleWindow c;
  c.set_always(false);
  c.start(0xFFFFFF00u);
  EXPECT(c.open(0x1000, false, false));
  EXPECT(!c.open(0x1000 + 120000, false, false));
  return finish();
}
