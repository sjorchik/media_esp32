// M9b/B: політика кешу секторів скану USB (usb/scan_cache_policy.h): пороги, раннє стиснення, ріст лише при спокійному BT, відсутність гойдання.
#include <unity.h>

#include "usb/scan_cache_policy.h"

using namespace ScanCachePolicy;

void setUp() {}
void tearDown() {}

static void test_reserve_includes_bt_spike() {
  TEST_ASSERT_EQUAL_UINT32(kUsbScanHeapReserve + kUsbScanBtSpike, kReserve);
  TEST_ASSERT_EQUAL_UINT32(kReserve + kUsbScanShrinkGuard, kShrinkBelow);
}

static void test_pick_slots_thresholds() {
  // поріг s слотів: kReserve + s·512 + Meta (kUsbScanCacheMetaBytes)
  const uint32_t m = kUsbScanCacheMetaBytes;
  TEST_ASSERT_EQUAL_UINT8(8, pickSlots(kReserve + 8 * 512 + m));
  TEST_ASSERT_EQUAL_UINT8(4, pickSlots(kReserve + 8 * 512 + m - 1));
  TEST_ASSERT_EQUAL_UINT8(4, pickSlots(kReserve + 4 * 512 + m));
  TEST_ASSERT_EQUAL_UINT8(2, pickSlots(kReserve + 4 * 512 + m - 1));
  TEST_ASSERT_EQUAL_UINT8(2, pickSlots(kReserve + 2 * 512 + m));
  TEST_ASSERT_EQUAL_UINT8(1, pickSlots(kReserve + 2 * 512 + m - 1));
  TEST_ASSERT_EQUAL_UINT8(1, pickSlots(kReserve + 1 * 512 + m));
  TEST_ASSERT_EQUAL_UINT8(0, pickSlots(kReserve + 1 * 512 + m - 1));
  TEST_ASSERT_EQUAL_UINT8(0, pickSlots(0));
}

static void test_initial_slots_needs_calm_bt() {
  TEST_ASSERT_EQUAL_UINT8(8, initialSlots(20000, true));
  TEST_ASSERT_EQUAL_UINT8(0, initialSlots(20000, false));
}

static void test_shrinks_before_reserve() {
  const uint32_t edge = kShrinkBelow;
  TEST_ASSERT_EQUAL_UINT8(4, tuneTarget(8, edge - 1, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(2, tuneTarget(4, edge - 1, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(0, tuneTarget(2, edge - 1, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(0, tuneTarget(1, edge - 1, false, 0));
  TEST_ASSERT_EQUAL_UINT8(0, tuneTarget(0, edge - 1, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(8, tuneTarget(8, edge, true, 99999));  // на самій межі — ще не стискаємо
}

static void test_grow_requires_calm_for_long_enough() {
  TEST_ASSERT_EQUAL_UINT8(2, tuneTarget(2, 20000, false, 99999));                    // BT зайнятий — не ростемо
  TEST_ASSERT_EQUAL_UINT8(2, tuneTarget(2, 20000, true, kUsbScanGrowCalmMs - 1));    // спокій ще замалий
  TEST_ASSERT_EQUAL_UINT8(8, tuneTarget(2, 20000, true, kUsbScanGrowCalmMs));        // вистачає heap і спокою
  TEST_ASSERT_EQUAL_UINT8(8, tuneTarget(8, 20000, true, 99999));                     // вже максимум
}

static void test_grow_respects_hysteresis() {
  // free − hyst має покривати вартість нового кешу: для 8 слотів потрібно kReserve + 8·512 + Meta + hyst
  const uint32_t need8 = kReserve + 8 * 512 + kUsbScanCacheMetaBytes + kUsbScanHeapHyst;
  TEST_ASSERT_EQUAL_UINT8(4, tuneTarget(2, need8 - 1, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(8, tuneTarget(2, need8, true, 99999));
}

static void test_no_oscillation_after_shrink() {
  // Було 8 слотів при free трохи нижче порога стиснення → 4 (звільняє ≈2 КБ). Після цього free = було + 2 КБ: ростити назад не можна.
  const uint32_t f = kShrinkBelow - 40;
  TEST_ASSERT_EQUAL_UINT8(4, tuneTarget(8, f, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(4, tuneTarget(4, f + 2048, true, 99999));
  TEST_ASSERT_EQUAL_UINT8(2, tuneTarget(4, f, true, 99999));  // і далі вниз, якщо heap так і не звільнився
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_reserve_includes_bt_spike);
  RUN_TEST(test_pick_slots_thresholds);
  RUN_TEST(test_initial_slots_needs_calm_bt);
  RUN_TEST(test_shrinks_before_reserve);
  RUN_TEST(test_grow_requires_calm_for_long_enough);
  RUN_TEST(test_grow_respects_hysteresis);
  RUN_TEST(test_no_oscillation_after_shrink);
  return UNITY_END();
}
