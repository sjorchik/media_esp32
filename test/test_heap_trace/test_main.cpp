// M9b/B: HeapTraceCore — кільце виділень, знімок на найнижчому free, обрізання імен, малі виділення не засмічують кільце.
#include <string.h>
#include <unity.h>

#include "util/heap_trace_core.h"

using namespace HeapTraceCore;

void setUp() {}
void tearDown() {}

static void test_no_snapshot_without_alloc() {
  Core c;
  Entry out[kN];
  uint32_t low = 0;
  TEST_ASSERT_EQUAL_UINT8(0, c.takeSnapshot(out, &low));
}

static void test_snapshot_at_new_low_oldest_first() {
  Core c;
  c.note(100, 20000, "app", 1);
  c.note(200, 19000, "BTC", 2);
  c.note(300, 7700, "uart", 3);  // новий мінімум
  Entry out[kN];
  uint32_t low = 0;
  TEST_ASSERT_EQUAL_UINT8(3, c.takeSnapshot(out, &low));
  TEST_ASSERT_EQUAL_UINT32(7700, low);
  TEST_ASSERT_EQUAL_UINT32(1, out[0].ms);
  TEST_ASSERT_EQUAL_STRING("app", out[0].name);
  TEST_ASSERT_EQUAL_STRING("uart", out[2].name);
  TEST_ASSERT_EQUAL_UINT32(300, out[2].size);
  TEST_ASSERT_EQUAL_UINT8(0, c.takeSnapshot(out, &low));  // повторно нового знімка немає
}

static void test_higher_free_does_not_replace_snapshot() {
  Core c;
  c.note(100, 9000, "a", 1);
  Entry out[kN];
  uint32_t low = 0;
  c.takeSnapshot(out, &low);
  c.note(100, 12000, "b", 2);  // вище за мінімум — знімка нема
  TEST_ASSERT_EQUAL_UINT8(0, c.takeSnapshot(out, &low));
  TEST_ASSERT_EQUAL_UINT32(9000, c.low());
}

static void test_small_allocs_count_for_low_but_not_in_ring() {
  Core c;
  c.note(100, 15000, "a", 1);
  c.note(8, 7000, "b", 2);  // мале виділення дає новий мінімум, але в кільце не йде
  Entry out[kN];
  uint32_t low = 0;
  TEST_ASSERT_EQUAL_UINT8(1, c.takeSnapshot(out, &low));
  TEST_ASSERT_EQUAL_UINT32(7000, low);
  TEST_ASSERT_EQUAL_STRING("a", out[0].name);
}

static void test_ring_wraps_keeps_last_n_in_order() {
  Core c;
  for (uint32_t i = 0; i < 25; i++) c.note(100 + i, 20000 - i, "t", i);  // кожне нове виділення — новий мінімум
  Entry out[kN];
  uint32_t low = 0;
  TEST_ASSERT_EQUAL_UINT8(kN, c.takeSnapshot(out, &low));
  TEST_ASSERT_EQUAL_UINT32(15, out[0].ms);          // найстаріше з останніх 10: 15..24
  TEST_ASSERT_EQUAL_UINT32(24, out[kN - 1].ms);
}

static void test_name_truncated_and_size_clamped() {
  Core c;
  c.note(70000, 1000, "very_long_task_name", 5);
  Entry out[kN];
  uint32_t low = 0;
  c.takeSnapshot(out, &low);
  TEST_ASSERT_EQUAL_UINT32(65535, out[0].size);
  TEST_ASSERT_EQUAL_STRING("very_", out[0].name);
  Core d;
  d.note(100, 1000, nullptr, 1);
  d.takeSnapshot(out, &low);
  TEST_ASSERT_EQUAL_STRING("?", out[0].name);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_no_snapshot_without_alloc);
  RUN_TEST(test_snapshot_at_new_low_oldest_first);
  RUN_TEST(test_higher_free_does_not_replace_snapshot);
  RUN_TEST(test_small_allocs_count_for_low_but_not_in_ring);
  RUN_TEST(test_ring_wraps_keeps_last_n_in_order);
  RUN_TEST(test_name_truncated_and_size_clamped);
  return UNITY_END();
}
