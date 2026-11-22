#include <stdint.h>
#include <unity.h>

#include "config.h"
#include "sources/bt_pair_core.h"

// M7a: чиста логіка пари й автозабування (без BT-стеку). Часи — умовні мс, як millis().

static BtPairCore make() {
  return BtPairCore(BtPairCore::Cfg{kPairWindowMs, kBtAuthFailForget, kBtConnectTimeoutMs, kBtAuthFailGraceMs});
}

void setUp(void) {}
void tearDown(void) {}

static void test_config_values() {
  TEST_ASSERT_EQUAL_UINT32(120000, kPairWindowMs);
  TEST_ASSERT_EQUAL_UINT8(2, kBtAuthFailForget);
  TEST_ASSERT_EQUAL_INT(9, kBtAuthFailStatus);
}

// ---------------- вікно пари ----------------

static void test_window_open_once_then_restart() {
  BtPairCore c = make();
  TEST_ASSERT_FALSE(c.windowOpen());
  TEST_ASSERT_TRUE(c.openWindow(1000) == BtPairCore::Open::Opened);   // подія BT,pairing, лише тут
  TEST_ASSERT_TRUE(c.windowOpen());
  TEST_ASSERT_TRUE(c.openWindow(50000) == BtPairCore::Open::Restarted);  // без нової події
  TEST_ASSERT_TRUE(c.openWindow(60000) == BtPairCore::Open::Restarted);
  TEST_ASSERT_TRUE(c.windowOpen());
}

static void test_window_restart_extends_timer() {
  BtPairCore c = make();
  c.openWindow(0);
  c.openWindow(100000);                       // новий кінець = 220000
  TEST_ASSERT_FALSE(c.tick(120000));          // початковий строк минув, але таймер перезапущено
  TEST_ASSERT_TRUE(c.windowOpen());
  TEST_ASSERT_FALSE(c.tick(219999));
  TEST_ASSERT_TRUE(c.tick(220000));           // рівно через kPairWindowMs від останнього відкриття
  TEST_ASSERT_FALSE(c.windowOpen());
}

static void test_window_expires_once() {
  BtPairCore c = make();
  c.openWindow(5000);
  TEST_ASSERT_FALSE(c.tick(5000 + kPairWindowMs - 1));
  TEST_ASSERT_TRUE(c.tick(5000 + kPairWindowMs));   // одна BT,disconnected,
  TEST_ASSERT_FALSE(c.tick(5000 + kPairWindowMs + 1));  // другий раз — ні
  TEST_ASSERT_FALSE(c.tick(5000 + 10 * kPairWindowMs));
  TEST_ASSERT_TRUE(c.openWindow(900000) == BtPairCore::Open::Opened);  // після закриття знову «Opened»
}

static void test_window_millis_wrap() {
  BtPairCore c = make();
  const uint32_t t0 = 0xFFFFFFFFu - 1000u;      // вікно перетинає обгортання uint32_t
  c.openWindow(t0);
  TEST_ASSERT_FALSE(c.tick(t0 + 1000));
  TEST_ASSERT_FALSE(c.tick(t0 + kPairWindowMs - 1));
  TEST_ASSERT_TRUE(c.tick(t0 + kPairWindowMs));
}

static void test_window_closed_by_connect_no_event() {
  BtPairCore c = make();
  c.openWindow(1000);
  c.onConnected();                              // підключення телефона: вікно закрито
  TEST_ASSERT_FALSE(c.windowOpen());
  TEST_ASSERT_FALSE(c.tick(1000 + kPairWindowMs));   // таймер потім не стріляє: BT,disconnected, не буде
  TEST_ASSERT_FALSE(c.closeOnExit());                // вихід із src=bt теж без події
}

static void test_window_closed_by_exit() {
  BtPairCore c = make();
  TEST_ASSERT_FALSE(c.closeOnExit());           // вікна не було — події немає
  c.openWindow(1000);
  TEST_ASSERT_TRUE(c.closeOnExit());            // вихід із src=bt без підключення → одна BT,disconnected,
  TEST_ASSERT_FALSE(c.windowOpen());
  TEST_ASSERT_FALSE(c.closeOnExit());           // повторно — ні
  TEST_ASSERT_FALSE(c.tick(1000 + kPairWindowMs));
}

static void test_reset_closes_window() {
  BtPairCore c = make();
  c.openWindow(0);
  c.reset();
  TEST_ASSERT_FALSE(c.windowOpen());
  TEST_ASSERT_FALSE(c.tick(kPairWindowMs));
}

// ---------------- автозабування ----------------

// Допоміжне: одна спроба реконекту модуля, що завершилась без підключення, з подією status:9 у її межах.
static bool attemptWithAuthFail(BtPairCore& c, uint32_t t) {
  c.attemptStarted(t);
  const bool r = c.onAuthFail(t + 300, true);
  c.attemptEnded(t + 400);
  return r;
}

static void test_two_in_a_row_forgets() {
  BtPairCore c = make();
  TEST_ASSERT_FALSE(attemptWithAuthFail(c, 1000));   // перша: 1/2
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());
  TEST_ASSERT_TRUE(attemptWithAuthFail(c, 9000));    // друга поспіль → забути
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());         // лічильник скинуто після забування
}

static void test_counter_resets_after_forget() {
  BtPairCore c = make();
  attemptWithAuthFail(c, 1000);
  TEST_ASSERT_TRUE(attemptWithAuthFail(c, 9000));
  TEST_ASSERT_FALSE(attemptWithAuthFail(c, 17000));  // новий відлік: знову 1/2, а не одразу забування
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());
  TEST_ASSERT_TRUE(attemptWithAuthFail(c, 25000));
}

static void test_success_resets_counter() {
  BtPairCore c = make();
  attemptWithAuthFail(c, 1000);
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());
  c.onConnected();                                   // успішне підключення
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
  TEST_ASSERT_FALSE(attemptWithAuthFail(c, 20000));  // знову перша з двох
  TEST_ASSERT_TRUE(attemptWithAuthFail(c, 28000));
}

static void test_bt_start_resets_counter() {
  BtPairCore c = make();
  attemptWithAuthFail(c, 1000);
  c.reset();                                         // старт BT (SRC,bt)
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
  TEST_ASSERT_FALSE(attemptWithAuthFail(c, 5000));   // 1/2, а не забування
}

static void test_other_failures_do_not_touch_counter() {
  BtPairCore c = make();
  attemptWithAuthFail(c, 1000);                      // 1/2
  // Таймаут: спроба без status:9 — ні збільшує, ні скидає
  c.attemptStarted(9000);
  c.attemptEnded(9000 + kBtConnectTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());
  // «Немає в зоні досяжності»: спроба завершилась розривом, без події GAP
  c.attemptStarted(20000);
  c.attemptEnded(21500);
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());
  TEST_ASSERT_TRUE(attemptWithAuthFail(c, 30000));   // друга status:9 «поспіль» (проміжні невдачі не рахуються)
}

static void test_ignored_outside_module_attempt() {
  BtPairCore c = make();
  // Жодної спроби модуля (телефон ініціює сам, ручне сполучення): status:9 ігнорується
  TEST_ASSERT_FALSE(c.onAuthFail(1000, true));
  TEST_ASSERT_FALSE(c.onAuthFail(1001, true));
  TEST_ASSERT_FALSE(c.onAuthFail(1002, true));
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
  // Спроба була, але давно завершилась (поза grace)
  c.attemptStarted(5000);
  c.attemptEnded(5500);
  TEST_ASSERT_FALSE(c.onAuthFail(5500 + kBtAuthFailGraceMs + 1, true));
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
  // Спроба закрита підключенням
  c.attemptStarted(8000);
  c.onConnected();
  TEST_ASSERT_FALSE(c.onAuthFail(8100, true));
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
}

static void test_only_saved_device_counts() {
  BtPairCore c = make();
  c.attemptStarted(1000);
  TEST_ASSERT_FALSE(c.onAuthFail(1100, false));      // інша адреса / немає збереженого пристрою
  TEST_ASSERT_FALSE(c.onAuthFail(1200, false));
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
  TEST_ASSERT_FALSE(c.onAuthFail(1300, true));       // збережений пристрій: 1/2
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());
}

static void test_late_gap_event_within_grace() {
  BtPairCore c = make();
  c.attemptStarted(1000);
  c.attemptEnded(1400);                              // A2DP DISCONNECTED прийшов раніше за auth_cmpl
  TEST_ASSERT_FALSE(c.onAuthFail(1400 + kBtAuthFailGraceMs - 1, true));
  TEST_ASSERT_EQUAL_UINT8(1, c.authFails());         // подію приписано спробі
}

static void test_attempt_timeout_window() {
  BtPairCore c = make();
  c.attemptStarted(1000);
  TEST_ASSERT_TRUE(c.attemptActive(1000 + kBtConnectTimeoutMs - 1));
  TEST_ASSERT_FALSE(c.attemptActive(1000 + kBtConnectTimeoutMs));
}

static void test_threshold_burst_in_one_tick() {
  // Дві події в одному знімку Inbox (authN=2): цикл у service() викликає onAuthFail двічі
  BtPairCore c = make();
  c.attemptStarted(1000);
  bool f = false;
  for (int i = 0; i < 2 && !f; i++) f = c.onAuthFail(1200, true);
  TEST_ASSERT_TRUE(f);
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
}

static void test_forget_does_not_touch_window() {
  BtPairCore c = make();
  c.openWindow(1000);
  c.attemptStarted(1000);
  c.onAuthFail(1100, true);
  c.onForgotten();                                   // BTFORGET під час вікна: вікно лишається, лічильник 0
  TEST_ASSERT_TRUE(c.windowOpen());
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
  TEST_ASSERT_FALSE(c.onAuthFail(1200, true));       // спроба закрита забуванням
  TEST_ASSERT_EQUAL_UINT8(0, c.authFails());
}

static void test_autoforget_then_pair_window_sequence() {
  // Сценарій автозабування при src=bt: забути (BT,disconnected,) і відкрити вікно (BT,pairing,) — «Opened», бо вікна не було.
  BtPairCore c = make();
  attemptWithAuthFail(c, 1000);
  const bool forgetNow = attemptWithAuthFail(c, 9000);
  TEST_ASSERT_TRUE(forgetNow);
  c.onForgotten();                                   // doForget()
  TEST_ASSERT_TRUE(c.openWindow(9500) == BtPairCore::Open::Opened);  // → BT,pairing,
  // Якщо вікно вже було відкрите (BTPAIR раніше) — лише перезапуск
  BtPairCore d = make();
  d.openWindow(0);
  attemptWithAuthFail(d, 1000);
  TEST_ASSERT_TRUE(attemptWithAuthFail(d, 9000));
  d.onForgotten();
  TEST_ASSERT_TRUE(d.openWindow(9500) == BtPairCore::Open::Restarted);
}

static void test_counter_saturates() {
  BtPairCore::Cfg cfg{kPairWindowMs, 255, kBtConnectTimeoutMs, kBtAuthFailGraceMs};
  BtPairCore c(cfg);
  c.attemptStarted(0);
  bool f = false;
  for (int i = 0; i < 300 && !f; i++) f = c.onAuthFail(10, true);
  TEST_ASSERT_TRUE(f);                               // поріг 255 досягається без переповнення
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_config_values);
  RUN_TEST(test_window_open_once_then_restart);
  RUN_TEST(test_window_restart_extends_timer);
  RUN_TEST(test_window_expires_once);
  RUN_TEST(test_window_millis_wrap);
  RUN_TEST(test_window_closed_by_connect_no_event);
  RUN_TEST(test_window_closed_by_exit);
  RUN_TEST(test_reset_closes_window);
  RUN_TEST(test_two_in_a_row_forgets);
  RUN_TEST(test_counter_resets_after_forget);
  RUN_TEST(test_success_resets_counter);
  RUN_TEST(test_bt_start_resets_counter);
  RUN_TEST(test_other_failures_do_not_touch_counter);
  RUN_TEST(test_ignored_outside_module_attempt);
  RUN_TEST(test_only_saved_device_counts);
  RUN_TEST(test_late_gap_event_within_grace);
  RUN_TEST(test_attempt_timeout_window);
  RUN_TEST(test_threshold_burst_in_one_tick);
  RUN_TEST(test_forget_does_not_touch_window);
  RUN_TEST(test_autoforget_then_pair_window_sequence);
  RUN_TEST(test_counter_saturates);
  return UNITY_END();
}
