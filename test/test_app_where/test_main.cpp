// M9b/C: AppWhere — стек міток «де зараз app», найдовша завершена мітка, формат рядка сторожі. Чиста логіка (native).
#include <string.h>
#include <unity.h>

#include "util/app_where.h"
#include "util/clock.h"

void setUp() {
  AppWhere::reset();
  NativeClock::set(1000);
  NativeClock::setAutoStep(0);
}
void tearDown() {}

static void test_no_marks() {
  AppWhere::Snap s = AppWhere::snapshot(nowMs());
  TEST_ASSERT_EQUAL_UINT8(0, s.depth);
  char b[64];
  AppWhere::format(s, b, sizeof b);
  TEST_ASSERT_NOT_NULL(strstr(b, "міток нема"));
}

static void test_single_mark_and_age() {
  APP_WHERE("audio:unmute");
  NativeClock::advance(250);
  AppWhere::Snap s = AppWhere::snapshot(nowMs());
  TEST_ASSERT_EQUAL_UINT8(1, s.depth);
  TEST_ASSERT_EQUAL_STRING("audio:unmute", s.where[0]);
  TEST_ASSERT_EQUAL_UINT32(250, s.sinceMs[0]);
  char b[96];
  AppWhere::format(s, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("app у audio:unmute 250 мс", b);
}

static void test_nested_innermost_first() {
  APP_WHERE("loop:sources");
  NativeClock::advance(10);
  {
    APP_WHERE("bt:a2d_disconnect");
    NativeClock::advance(40);
    AppWhere::Snap s = AppWhere::snapshot(nowMs());
    TEST_ASSERT_EQUAL_UINT8(2, s.depth);
    TEST_ASSERT_EQUAL_STRING("bt:a2d_disconnect", s.where[0]);
    TEST_ASSERT_EQUAL_UINT32(40, s.sinceMs[0]);
    TEST_ASSERT_EQUAL_STRING("loop:sources", s.where[1]);
    TEST_ASSERT_EQUAL_UINT32(50, s.sinceMs[1]);
    char b[128];
    AppWhere::format(s, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("app у bt:a2d_disconnect 40 мс (< loop:sources 50 мс)", b);
  }
  AppWhere::Snap s2 = AppWhere::snapshot(nowMs());  // внутрішня знята, зовнішня діє
  TEST_ASSERT_EQUAL_UINT8(1, s2.depth);
  TEST_ASSERT_EQUAL_STRING("loop:sources", s2.where[0]);
}

static void test_worst_is_longest_finished() {
  { APP_WHERE("a"); NativeClock::advance(5); }
  { APP_WHERE("b"); NativeClock::advance(80); }
  { APP_WHERE("c"); NativeClock::advance(20); }
  AppWhere::Snap s = AppWhere::snapshot(nowMs());
  TEST_ASSERT_EQUAL_UINT8(0, s.depth);
  TEST_ASSERT_EQUAL_STRING("b", s.worstWhere);
  TEST_ASSERT_EQUAL_UINT32(80, s.worstMs);
}

static void test_overflow_depth_keeps_top_marks_exact() {
  APP_WHERE("l1");
  APP_WHERE("l2");
  APP_WHERE("l3");
  APP_WHERE("l4");
  {
    APP_WHERE("l5-не-влізла");  // п'ята мітка не відстежується й не псує стек
    AppWhere::Snap s = AppWhere::snapshot(nowMs());
    TEST_ASSERT_EQUAL_UINT8(AppWhere::kDepth, s.depth);
    TEST_ASSERT_EQUAL_STRING("l4", s.where[0]);
  }
  AppWhere::Snap s = AppWhere::snapshot(nowMs());  // після виходу з блоку l5 стек не зсунувся
  TEST_ASSERT_EQUAL_UINT8(AppWhere::kDepth, s.depth);
  TEST_ASSERT_EQUAL_STRING("l4", s.where[0]);
}

static void test_format_truncates_safely() {
  APP_WHERE("дуже-довга-мітка-для-перевірки-обрізання");
  AppWhere::Snap s = AppWhere::snapshot(nowMs());
  char b[16];
  const size_t n = AppWhere::format(s, b, sizeof b);
  TEST_ASSERT_TRUE(n < sizeof b);
  TEST_ASSERT_EQUAL_UINT8(0, (uint8_t)b[n]);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_no_marks);
  RUN_TEST(test_single_mark_and_age);
  RUN_TEST(test_nested_innermost_first);
  RUN_TEST(test_worst_is_longest_finished);
  RUN_TEST(test_overflow_depth_keeps_top_marks_exact);
  RUN_TEST(test_format_truncates_safely);
  return UNITY_END();
}
