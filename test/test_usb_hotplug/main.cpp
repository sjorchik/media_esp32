// M11f: unit-тести на ПК — політика автовідкриття USB при вставленні флешки (sources/usb_hotplug_policy.h).
#include <unity.h>

#include "sources/usb_hotplug_policy.h"

void setUp(void) {}
void tearDown(void) {}

using UsbHotplug::Env;
using UsbHotplug::Verdict;
using UsbHotplug::decide;

static const SrcId kSrcs[] = {SrcId::Off, SrcId::BT, SrcId::SD, SrcId::USB};
static const PlayState kStates[] = {PlayState::Idle, PlayState::Scan, PlayState::Play, PlayState::Pause, PlayState::Stop};

static Env env(SrcId s, PlayState st, bool list, bool before, bool after, bool busy = false) { return Env{s, st, list, before, after, busy}; }
static int V(Verdict v) { return (int)v; }
static int V(PlayState s) { return (int)s; }

// Еталон з рішень планувальника 1–3: Open ⇔ src=usb, idle, списку немає, presence 0→1, відкриття/скан не йдуть.
static bool expectOpen(const Env& e) {
  return e.src == SrcId::USB && e.state == PlayState::Idle && !e.listOpen && !e.presBefore && e.presAfter && !e.busy;
}

static void test_usb_idle_insert_opens() {  // сценарій власника: src=usb, idle, LISTID=0, MEDIA,1,0 → MEDIA,1,1
  TEST_ASSERT_EQUAL(V(Verdict::Open), V(decide(env(SrcId::USB, PlayState::Idle, false, false, true))));
}

static void test_sd_bt_off_never_act() {  // рішення 2: для sd|bt|off лише MEDIA — дії немає за жодної комбінації
  const SrcId other[] = {SrcId::Off, SrcId::BT, SrcId::SD};
  int opens = 0;
  for (SrcId s : other)
    for (PlayState st : kStates)
      for (int list = 0; list < 2; list++)
        for (int b = 0; b < 2; b++)
          for (int a = 0; a < 2; a++)
            for (int busy = 0; busy < 2; busy++) opens += decide(env(s, st, list, b, a, busy)) == Verdict::Open;
  TEST_ASSERT_EQUAL_INT(0, opens);
  for (SrcId s : other)  // найсприятливіший для відкриття випадок усе одно WrongSrc
    TEST_ASSERT_EQUAL(V(Verdict::WrongSrc), V(decide(env(s, PlayState::Idle, false, false, true))));
}

static void test_insert_during_scan_or_open_no_action() {  // вставлення під час відкриття/скану
  TEST_ASSERT_EQUAL(V(Verdict::Busy), V(decide(env(SrcId::USB, PlayState::Scan, false, false, true))));
  TEST_ASSERT_EQUAL(V(Verdict::Busy), V(decide(env(SrcId::USB, PlayState::Scan, true, false, true))));
  TEST_ASSERT_EQUAL(V(Verdict::Busy), V(decide(env(SrcId::USB, PlayState::Idle, false, false, true, /*busy*/ true))));  // wantsFastLoop при idle
}

static void test_play_pause_stop_with_list_no_action() {  // стан play|pause|stop із чинним списком
  const PlayState act[] = {PlayState::Play, PlayState::Pause, PlayState::Stop};
  for (PlayState st : act) {
    TEST_ASSERT_EQUAL(V(Verdict::Active), V(decide(env(SrcId::USB, st, true, false, true))));
    TEST_ASSERT_EQUAL(V(Verdict::Active), V(decide(env(SrcId::USB, st, false, false, true))));  // обережно: і без списку не чіпаємо
  }
}

static void test_idle_with_list_no_action() {
  TEST_ASSERT_EQUAL(V(Verdict::HasList), V(decide(env(SrcId::USB, PlayState::Idle, true, false, true))));
}

static void test_only_rising_edge() {  // 1→0, без зміни (0,0) і (1,1) — дії немає
  TEST_ASSERT_EQUAL(V(Verdict::NoInsert), V(decide(env(SrcId::USB, PlayState::Idle, false, true, false))));
  TEST_ASSERT_EQUAL(V(Verdict::NoInsert), V(decide(env(SrcId::USB, PlayState::Idle, false, false, false))));
  TEST_ASSERT_EQUAL(V(Verdict::NoInsert), V(decide(env(SrcId::USB, PlayState::Idle, false, true, true))));
}

static void test_exhaustive_matrix() {  // src × стан × список × presence до/після × busy = 4·5·2·2·2·2 = 320 комбінацій
  int n = 0, bad = 0, opens = 0;
  for (SrcId s : kSrcs)
    for (PlayState st : kStates)
      for (int list = 0; list < 2; list++)
        for (int b = 0; b < 2; b++)
          for (int a = 0; a < 2; a++)
            for (int busy = 0; busy < 2; busy++) {
              const Env e = env(s, st, list, b, a, busy);
              const bool open = decide(e) == Verdict::Open;
              n++;
              opens += open;
              if (open != expectOpen(e)) bad++;
            }
  TEST_ASSERT_EQUAL_INT(320, n);
  TEST_ASSERT_EQUAL_INT(0, bad);
  TEST_ASSERT_EQUAL_INT(1, opens);  // єдина комбінація: usb, idle, без списку, 0→1, не busy
}

static void test_reason_priority() {  // WrongSrc → NoInsert → Busy → Active → HasList
  TEST_ASSERT_EQUAL(V(Verdict::WrongSrc), V(decide(env(SrcId::SD, PlayState::Scan, true, true, false, true))));
  TEST_ASSERT_EQUAL(V(Verdict::NoInsert), V(decide(env(SrcId::USB, PlayState::Scan, true, true, true, true))));
  TEST_ASSERT_EQUAL(V(Verdict::Busy), V(decide(env(SrcId::USB, PlayState::Scan, true, false, true, true))));
  TEST_ASSERT_EQUAL(V(Verdict::Active), V(decide(env(SrcId::USB, PlayState::Play, true, false, true))));
  TEST_ASSERT_EQUAL(V(Verdict::HasList), V(decide(env(SrcId::USB, PlayState::Idle, true, false, true))));
}

// Мінімальна модель SourceManager для сценаріїв послідовностей подій (поведінку SdSource моделюємо лише в обсязі, потрібному політиці):
// вставлення → політика → Open: state=scan; виймання (дебаунс уже пройдено): SdSource::onMedia скидає state=idle і список; невдача: idle.
struct Sim {
  SrcId src = SrcId::USB;
  PlayState st = PlayState::Idle;
  bool list = false;
  bool pres = false;
  int opens = 0;
  void insert() {  // подія MEDIA usb 0→1 (якщо presence вже 1 — події немає, takeChange нічого не дасть)
    if (pres) return;
    const Env e = env(src, st, list, pres, true, st == PlayState::Scan);
    pres = true;
    if (decide(e) == Verdict::Open) {
      opens++;
      st = PlayState::Scan;
    }
  }
  void remove() {  // MEDIA usb 1→0: стоп сесії/відкриття, список втрачено, idle
    if (!pres) return;
    pres = false;
    if (src == SrcId::USB) st = PlayState::Idle;
    list = false;
  }
  void openOk() { if (st == PlayState::Scan) { st = PlayState::Play; list = true; } }  // скан завершено: LISTID, play
  void openFail() { if (st == PlayState::Scan) st = PlayState::Idle; }                  // STATE,usb,idle + ERR,no_media
};

static void test_quick_unplug_replug_five_times() {  // п'ять швидких виймань/вставлень поспіль: кожна вставка — одна спроба, без накопичення
  Sim s;
  s.pres = true;
  s.st = PlayState::Play;
  s.list = true;
  for (int i = 0; i < 5; i++) {
    s.remove();
    TEST_ASSERT_EQUAL(V(PlayState::Idle), V(s.st));
    s.insert();
    TEST_ASSERT_EQUAL(V(PlayState::Scan), V(s.st));
  }
  TEST_ASSERT_EQUAL_INT(5, s.opens);  // 1 спроба на вставлення, не більше
  TEST_ASSERT_TRUE(s.pres);
  s.openOk();
  TEST_ASSERT_EQUAL(V(PlayState::Play), V(s.st));
}

static void test_replug_while_scanning_no_second_open() {  // виймання/вставлення, поки відкриття ще йде: виймання перериває, вставлення відкриває знову, але не двічі
  Sim s;
  s.insert();  // опен 1 → scan
  TEST_ASSERT_EQUAL_INT(1, s.opens);
  s.insert();  // дубль: presence вже 1 → події немає
  s.insert();
  TEST_ASSERT_EQUAL_INT(1, s.opens);
  s.remove();  // abortOpen → idle
  s.insert();  // нова вставка → нова спроба
  TEST_ASSERT_EQUAL_INT(2, s.opens);
  // вставлення, що прийшло, поки стан ще scan (наприклад, виймання не дійшло до SdSource): Busy
  TEST_ASSERT_EQUAL(V(Verdict::Busy), V(decide(env(SrcId::USB, PlayState::Scan, false, false, true))));
}

static void test_one_attempt_after_failure() {  // невдача → idle; без нового фронту presence повторів немає
  Sim s;
  s.insert();
  TEST_ASSERT_EQUAL_INT(1, s.opens);
  s.openFail();
  TEST_ASSERT_EQUAL(V(PlayState::Idle), V(s.st));
  for (int i = 0; i < 20; i++) {  // presence лишається 1: takeChange нічого не повертає; навіть якщо політику викликали б — NoInsert
    s.insert();
    TEST_ASSERT_EQUAL(V(Verdict::NoInsert), V(decide(env(SrcId::USB, s.st, s.list, true, true))));
  }
  TEST_ASSERT_EQUAL_INT(1, s.opens);
  s.remove();
  s.insert();  // нова вставка — нова одна спроба
  TEST_ASSERT_EQUAL_INT(2, s.opens);
}

static void test_other_sources_sequence_only_media() {  // src=sd|bt|off: жодних відкриттів на послідовності вставлень/виймань
  const SrcId other[] = {SrcId::Off, SrcId::BT, SrcId::SD};
  for (SrcId o : other) {
    Sim s;
    s.src = o;
    for (int i = 0; i < 5; i++) {
      s.remove();
      s.insert();
    }
    TEST_ASSERT_EQUAL_INT(0, s.opens);
    TEST_ASSERT_EQUAL(V(PlayState::Idle), V(s.st));
  }
}

static void test_verdict_names_distinct() {
  const Verdict v[] = {Verdict::Open, Verdict::WrongSrc, Verdict::NoInsert, Verdict::Busy, Verdict::Active, Verdict::HasList};
  for (int i = 0; i < 6; i++)
    for (int j = i + 1; j < 6; j++) TEST_ASSERT_TRUE(UsbHotplug::verdictName(v[i]) != UsbHotplug::verdictName(v[j]));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_usb_idle_insert_opens);
  RUN_TEST(test_sd_bt_off_never_act);
  RUN_TEST(test_insert_during_scan_or_open_no_action);
  RUN_TEST(test_play_pause_stop_with_list_no_action);
  RUN_TEST(test_idle_with_list_no_action);
  RUN_TEST(test_only_rising_edge);
  RUN_TEST(test_exhaustive_matrix);
  RUN_TEST(test_reason_priority);
  RUN_TEST(test_quick_unplug_replug_five_times);
  RUN_TEST(test_replug_while_scanning_no_second_open);
  RUN_TEST(test_one_attempt_after_failure);
  RUN_TEST(test_other_sources_sequence_only_media);
  RUN_TEST(test_verdict_names_distinct);
  return UNITY_END();
}
