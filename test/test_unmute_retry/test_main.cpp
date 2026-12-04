// M9b: UnmuteRetry — повтор unmute() після збою мʼютекса: пауза між спробами, ліміт, скасування мʼютом/успіхом.
#include <unity.h>

#include "audio/unmute_retry.h"

void setUp() {}
void tearDown() {}

using A = UnmuteRetry::Act;

static void test_idle_does_nothing() {
  UnmuteRetry r;
  TEST_ASSERT_TRUE(r.poll(5000, 5, 250) == A::None);
}

static void test_waits_gap_then_tries() {
  UnmuteRetry r;
  r.fail(1000);
  TEST_ASSERT_TRUE(r.poll(1100, 5, 250) == A::None);   // ще рано
  TEST_ASSERT_TRUE(r.poll(1249, 5, 250) == A::None);
  TEST_ASSERT_TRUE(r.poll(1250, 5, 250) == A::Try);
  TEST_ASSERT_EQUAL_UINT8(1, r.tries);
  TEST_ASSERT_TRUE(r.poll(1300, 5, 250) == A::None);   // пауза рахується від останньої спроби
}

static void test_limit_then_give_up_once() {
  UnmuteRetry r;
  uint32_t t = 0;
  r.fail(t);
  for (int i = 0; i < 5; i++) {
    t += 250;
    TEST_ASSERT_TRUE(r.poll(t, 5, 250) == A::Try);
    r.fail(t);  // повтор знову не вдався
  }
  t += 250;
  TEST_ASSERT_TRUE(r.poll(t, 5, 250) == A::GiveUp);
  TEST_ASSERT_FALSE(r.pending);
  t += 250;
  TEST_ASSERT_TRUE(r.poll(t, 5, 250) == A::None);      // після відмови тиша
}

static void test_success_or_mute_clears() {
  UnmuteRetry r;
  r.fail(0);
  r.poll(250, 5, 250);
  r.clear();  // unmute вдався або був mute()
  TEST_ASSERT_FALSE(r.pending);
  TEST_ASSERT_EQUAL_UINT8(0, r.tries);
  TEST_ASSERT_TRUE(r.poll(9999, 5, 250) == A::None);
}

static void test_millis_wraparound() {
  UnmuteRetry r;
  r.fail(0xFFFFFF00u);
  TEST_ASSERT_TRUE(r.poll(0xFFFFFF00u + 100, 5, 250) == A::None);  // now після переповнення
  TEST_ASSERT_TRUE(r.poll(0xFFFFFF00u + 250, 5, 250) == A::Try);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_idle_does_nothing);
  RUN_TEST(test_waits_gap_then_tries);
  RUN_TEST(test_limit_then_give_up_once);
  RUN_TEST(test_success_or_mute_clears);
  RUN_TEST(test_millis_wraparound);
  return UNITY_END();
}
