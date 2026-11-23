// Unit-тести M7b на ПК: логіка автостарту (sources/autostart_core)
#include <unity.h>

#include "config.h"
#include "sources/autostart_core.h"

void setUp(void) {}
void tearDown(void) {}

using Autostart::Env;
using Autostart::Progress;
using Autostart::Verdict;

static Env env(bool en, bool prot, SrcId last, bool sd, bool usb) { return Env{en, prot, (uint8_t)last, sd, usb}; }

static void test_default_is_on() { TEST_ASSERT_EQUAL(1, kAutostartDefault); }

static void test_allowed_for_each_source() {
  TEST_ASSERT_EQUAL((int)Verdict::Start, (int)Autostart::decide(env(true, false, SrcId::BT, false, false)));  // bt без носіїв
  TEST_ASSERT_EQUAL((int)Verdict::Start, (int)Autostart::decide(env(true, false, SrcId::SD, true, false)));
  TEST_ASSERT_EQUAL((int)Verdict::Start, (int)Autostart::decide(env(true, false, SrcId::USB, false, true)));
}

static void test_disabled() {  // AUTOSTART=0 — старт із src=off, навіть коли все інше дозволяє
  const SrcId all[] = {SrcId::BT, SrcId::SD, SrcId::USB};
  for (SrcId s : all) TEST_ASSERT_EQUAL((int)Verdict::Disabled, (int)Autostart::decide(env(false, false, s, true, true)));
}

static void test_boot_guard_protect_blocks() {  // crash-loop: автостарт заборонено
  const SrcId all[] = {SrcId::BT, SrcId::SD, SrcId::USB};
  for (SrcId s : all) TEST_ASSERT_EQUAL((int)Verdict::Protect, (int)Autostart::decide(env(true, true, s, true, true)));
}

static void test_no_saved_source() {  // немає збереженого останнього джерела (0) або значення поза діапазоном
  TEST_ASSERT_EQUAL((int)Verdict::NoSource, (int)Autostart::decide(env(true, false, SrcId::Off, true, true)));
  Env e = env(true, false, SrcId::BT, true, true);
  e.lastSrc = 4;
  TEST_ASSERT_EQUAL((int)Verdict::NoSource, (int)Autostart::decide(e));
  e.lastSrc = 255;
  TEST_ASSERT_EQUAL((int)Verdict::NoSource, (int)Autostart::decide(e));
}

static void test_no_media() {  // носія немає — src=off без ERR
  TEST_ASSERT_EQUAL((int)Verdict::NoMedia, (int)Autostart::decide(env(true, false, SrcId::SD, false, true)));
  TEST_ASSERT_EQUAL((int)Verdict::NoMedia, (int)Autostart::decide(env(true, false, SrcId::USB, true, false)));
}

static void test_reason_priority() {  // Disabled → Protect → NoSource → NoMedia
  TEST_ASSERT_EQUAL((int)Verdict::Disabled, (int)Autostart::decide(env(false, true, SrcId::Off, false, false)));
  TEST_ASSERT_EQUAL((int)Verdict::Protect, (int)Autostart::decide(env(true, true, SrcId::Off, false, false)));
  TEST_ASSERT_EQUAL((int)Verdict::NoSource, (int)Autostart::decide(env(true, false, SrcId::Off, false, false)));
}

static void test_progress_usb_sd() {
  TEST_ASSERT_EQUAL((int)Progress::Wait, (int)Autostart::progress(SrcId::USB, PlayState::Scan));
  TEST_ASSERT_EQUAL((int)Progress::Wait, (int)Autostart::progress(SrcId::SD, PlayState::Scan));
  TEST_ASSERT_EQUAL((int)Progress::Revert, (int)Autostart::progress(SrcId::USB, PlayState::Idle));  // відкриття не вдалось → off
  TEST_ASSERT_EQUAL((int)Progress::Revert, (int)Autostart::progress(SrcId::SD, PlayState::Idle));   // порожній носій
  TEST_ASSERT_EQUAL((int)Progress::Done, (int)Autostart::progress(SrcId::SD, PlayState::Play));
  TEST_ASSERT_EQUAL((int)Progress::Done, (int)Autostart::progress(SrcId::USB, PlayState::Stop));
  TEST_ASSERT_EQUAL((int)Progress::Done, (int)Autostart::progress(SrcId::SD, PlayState::Pause));
}

static void test_progress_bt_and_off_done_at_once() {
  const PlayState st[] = {PlayState::Idle, PlayState::Scan, PlayState::Play, PlayState::Pause, PlayState::Stop};
  for (PlayState s : st) {
    TEST_ASSERT_EQUAL((int)Progress::Done, (int)Autostart::progress(SrcId::BT, s));  // bt у idle до звʼязку — це не відмова
    TEST_ASSERT_EQUAL((int)Progress::Done, (int)Autostart::progress(SrcId::Off, s));
  }
}

// Сценарій: USB у збірці з CH376 — присутність невідома → старт; відкриття не вдалось → Revert (src=off, без ERR)
static void test_usb_unknown_presence_then_fail() {
  const Env e = env(true, false, SrcId::USB, false, /*usbMayOpen*/ true);
  TEST_ASSERT_EQUAL((int)Verdict::Start, (int)Autostart::decide(e));
  TEST_ASSERT_EQUAL((int)Progress::Wait, (int)Autostart::progress(SrcId::USB, PlayState::Scan));
  TEST_ASSERT_EQUAL((int)Progress::Revert, (int)Autostart::progress(SrcId::USB, PlayState::Idle));
}

static void test_verdict_names_distinct() {
  const Verdict v[] = {Verdict::Start, Verdict::Disabled, Verdict::Protect, Verdict::NoSource, Verdict::NoMedia};
  for (int i = 0; i < 5; i++)
    for (int j = i + 1; j < 5; j++) TEST_ASSERT_TRUE(Autostart::verdictName(v[i]) != Autostart::verdictName(v[j]));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_default_is_on);
  RUN_TEST(test_allowed_for_each_source);
  RUN_TEST(test_disabled);
  RUN_TEST(test_boot_guard_protect_blocks);
  RUN_TEST(test_no_saved_source);
  RUN_TEST(test_no_media);
  RUN_TEST(test_reason_priority);
  RUN_TEST(test_progress_usb_sd);
  RUN_TEST(test_progress_bt_and_off_done_at_once);
  RUN_TEST(test_usb_unknown_presence_then_fail);
  RUN_TEST(test_verdict_names_distinct);
  return UNITY_END();
}
