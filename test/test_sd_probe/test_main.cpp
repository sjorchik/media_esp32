// Тести M8/5: політика опитування картки SD без детектора (media/sd_probe_policy.h).
// Запуск: pio test -e native -f test_sd_probe
#include <stdint.h>
#include <unity.h>

#include "media/sd_probe_policy.h"

void setUp() {}
void tearDown() {}

namespace {

constexpr uint32_t kInterval = 3000, kActive = 1000;

void test_gate_matrix() {  // під BT/USB (SD не активне, src ≠ off) опитування заборонено; з детектором — політика не діє
  TEST_ASSERT_TRUE(SdProbe::mayProbe(false, false, true));    // src=off
  TEST_ASSERT_TRUE(SdProbe::mayProbe(false, true, false));    // src=sd
  TEST_ASSERT_FALSE(SdProbe::mayProbe(false, false, false));  // src=bt або usb
  TEST_ASSERT_TRUE(SdProbe::mayProbe(true, false, false));    // детектор увімкнено: як раніше
}

void test_sched_interval_and_wrap() {
  SdProbe::Sched s;
  TEST_ASSERT_TRUE(s.due(0));  // перша проба одразу (завантаження)
  s.done(100, kInterval);
  TEST_ASSERT_FALSE(s.due(100 + kInterval - 1));
  TEST_ASSERT_TRUE(s.due(100 + kInterval));
  s.done(0xFFFFFFFFu - 500, kInterval);  // перехід millis() через 2^32
  TEST_ASSERT_FALSE(s.due(0xFFFFFFFFu - 400));
  TEST_ASSERT_TRUE(s.due(2600));
}

void test_urgent_bypasses_schedule_once() {
  SdProbe::Sched s;
  s.done(1000, kInterval);
  TEST_ASSERT_FALSE(s.due(1500));
  s.request();
  TEST_ASSERT_TRUE(s.due(1500));
  s.done(1500, kInterval);
  TEST_ASSERT_FALSE(s.due(1600));
}

void test_activity_window() {  // під час відтворення (читання щойно було) пробу сектора пропускаємо; у спокої — ні; позачергова — ніколи
  TEST_ASSERT_TRUE(SdProbe::skipForActivity(5000, 4500, kActive, false));
  TEST_ASSERT_FALSE(SdProbe::skipForActivity(5000, 3900, kActive, false));
  TEST_ASSERT_FALSE(SdProbe::skipForActivity(5000, 4900, kActive, true));
}

// Модель src=off, картка змонтована; виймання в довільний момент. Проба сектора раз на 3 с; успішні проби оновлюють «останнє читання».
// Виймання має бути виявлено НА НАСТУПНОМУ опитуванні (вікно активності 1 с < інтервалу 3 с, тож воно проби не маскує).
void test_removal_detected_at_next_probe_src_off() {
  for (uint32_t phase = 0; phase < kInterval; phase += 37) {
    SdProbe::Sched s;
    uint32_t lastOk = 0;
    s.done(0, kInterval);  // змонтовано в t=0; проби в 3000, 6000, …
    const uint32_t tRem = phase + 100;  // виймання в довільну фазу
    uint32_t detectedAt = 0;
    for (uint32_t t = 1; t < 20000 && !detectedAt; t++) {
      if (!s.due(t)) continue;
      s.done(t, kInterval);
      if (SdProbe::skipForActivity(t, lastOk, kActive, false)) continue;
      if (t >= tRem) detectedAt = t;  // картки немає → проба не вдалась → Removed
      else lastOk = t;                // картка на місці → успішне читання
    }
    TEST_ASSERT_TRUE(detectedAt != 0);
    TEST_ASSERT_TRUE(detectedAt - tRem <= kInterval);
  }
}

void test_insertion_within_4s() {
  for (uint32_t phase = 0; phase < kInterval; phase += 53) {
    SdProbe::Sched s;
    s.done(0, kInterval);  // розклад: проби в 3000, 6000, …
    const uint32_t tIns = phase;  // вставили в довільний момент між пробами
    uint32_t seenAt = 0;
    for (uint32_t t = 0; t < 10000; t++) {
      if (s.due(t)) {
        s.done(t, kInterval);
        if (t >= tIns) { seenAt = t; break; }
      }
    }
    TEST_ASSERT_TRUE(seenAt - tIns <= kInterval);  // + проба ≈0,1–0,3 с = ≤ ≈4 с
  }
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_gate_matrix);
  RUN_TEST(test_sched_interval_and_wrap);
  RUN_TEST(test_urgent_bypasses_schedule_once);
  RUN_TEST(test_activity_window);
  RUN_TEST(test_removal_detected_at_next_probe_src_off);
  RUN_TEST(test_insertion_within_4s);
  return UNITY_END();
}
