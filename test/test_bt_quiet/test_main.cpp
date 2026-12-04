// M9b/B: BtQuiet::quiet — «тиша» BT-лінку перед відкриттям USB.
#include <unity.h>

#include "sources/bt_quiet.h"

void setUp() {}
void tearDown() {}

static void test_never_seen_is_quiet() { TEST_ASSERT_TRUE(BtQuiet::quiet(false, false, 0, 5, 1500)); }
static void test_busy_is_never_quiet() { TEST_ASSERT_FALSE(BtQuiet::quiet(true, false, 0, 99999, 1500)); }
static void test_recent_event_not_quiet() {
  // з логу: BT,disconnected за 6 мс до відкриття — раніше відкриття стартувало, тепер чекає
  TEST_ASSERT_FALSE(BtQuiet::quiet(false, true, 252244, 252250, 1500));
  TEST_ASSERT_FALSE(BtQuiet::quiet(false, true, 252244, 252244 + 1499, 1500));
}
static void test_quiet_after_window() {
  TEST_ASSERT_TRUE(BtQuiet::quiet(false, true, 252244, 252244 + 1500, 1500));
  TEST_ASSERT_TRUE(BtQuiet::quiet(false, true, 252244, 252244 + 4000, 1500));
}
static void test_millis_wraparound() {
  const uint32_t last = 0xFFFFFF00u;  // подія перед переповненням
  TEST_ASSERT_FALSE(BtQuiet::quiet(false, true, last, last + 1000, 1500));  // now = 0x000002E8 після переповнення
  TEST_ASSERT_TRUE(BtQuiet::quiet(false, true, last, last + 1500, 1500));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_never_seen_is_quiet);
  RUN_TEST(test_busy_is_never_quiet);
  RUN_TEST(test_recent_event_not_quiet);
  RUN_TEST(test_quiet_after_window);
  RUN_TEST(test_millis_wraparound);
  return UNITY_END();
}
