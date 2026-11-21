// Тести M4c3: єдина точка запису NVS із замком USB (NvsGate), ліниве виділення USB-структур (LazySlot).
// Запуск: pio test -e native -f test_usb_m4c3
#include <stdio.h>
#include <stdlib.h>
#include <unity.h>

#include <new>

#include "config.h"
#include "storage/nvs_gate.h"
#include "util/lazy_slot.h"

static long g_live = 0;
static bool g_failAlloc = false;
void* operator new(size_t n) {
  void* p = malloc(n ? n : 1);
  if (!p) abort();
  g_live++;
  return p;
}
void* operator new[](size_t n) { return operator new(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  if (g_failAlloc) return nullptr;
  void* p = malloc(n ? n : 1);
  if (p) g_live++;
  return p;
}
void operator delete(void* p) noexcept { if (p) { g_live--; free(p); } }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { operator delete(p); }

void setUp() {
  NvsGate::install(nullptr);
  NvsGate::resetStats();
  g_failAlloc = false;
}
void tearDown() { NvsGate::install(nullptr); }

namespace {

// Детермінована модель замка USB (без потоків): рекурсивний замок із глибиною й «власником».
// owner: 0 — вільно, 1 — тримає обмін із чіпом (читач/скан), 2 — тримає запис NVS.
int g_owner = 0, g_depth = 0, g_lockCalls = 0, g_unlockCalls = 0;
bool g_active = false;
int g_overlap = 0;  // скільки разів обмін і запис опинились одночасно
bool hActive() { return g_active; }
bool hLock(uint32_t) {  // викликається з Scope (власник 2)
  g_lockCalls++;
  if (g_owner == 1) return false;  // обмін тримає замок: запис не отримує його (у реалі чекає до kUsbLockWaitMs)
  g_owner = 2;
  g_depth++;
  return true;
}
void hUnlock() {
  g_unlockCalls++;
  if (--g_depth == 0) g_owner = 0;
}
const NvsGate::Hooks kHooks{hActive, hLock, hUnlock};

// Обмін із чіпом: бере той самий замок (як Lk у UsbVolume). false — замок зайнятий записом.
bool exchangeBegin() {
  if (g_owner == 2) return false;
  g_owner = 1;
  g_depth++;
  return true;
}
void exchangeEnd() {
  if (--g_depth == 0) g_owner = 0;
}

void resetModel() {
  g_owner = g_depth = g_lockCalls = g_unlockCalls = g_overlap = 0;
  g_active = false;
}

void test_gate_inactive_no_lock() {
  resetModel();
  NvsGate::install(&kHooks);
  { NvsGate::Scope s; TEST_ASSERT_FALSE(s.locked()); }
  TEST_ASSERT_EQUAL_INT(0, g_lockCalls);
  TEST_ASSERT_EQUAL_UINT32(1, NvsGate::stats().writes);
  TEST_ASSERT_EQUAL_UINT32(0, NvsGate::stats().locked);
}

void test_gate_active_locks_and_unlocks() {
  resetModel();
  g_active = true;
  NvsGate::install(&kHooks);
  {
    NvsGate::Scope s;
    TEST_ASSERT_TRUE(s.locked());
    TEST_ASSERT_EQUAL_INT(1, g_lockCalls);
    TEST_ASSERT_EQUAL_INT(0, g_unlockCalls);  // замок тримається до кінця запису
  }
  TEST_ASSERT_EQUAL_INT(1, g_unlockCalls);
  TEST_ASSERT_EQUAL_INT(0, g_owner);
  TEST_ASSERT_EQUAL_UINT32(1, NvsGate::stats().locked);
}

void test_gate_no_hooks_is_noop() {
  resetModel();
  NvsGate::install(nullptr);
  { NvsGate::Scope s; TEST_ASSERT_FALSE(s.locked()); }
  TEST_ASSERT_EQUAL_UINT32(1, NvsGate::stats().writes);
}

void test_gate_exchange_cannot_start_during_write() {  // «і навпаки»: під час запису обмін із чіпом не стартує
  resetModel();
  g_active = true;
  NvsGate::install(&kHooks);
  {
    NvsGate::Scope s;
    TEST_ASSERT_TRUE(s.locked());
    TEST_ASSERT_FALSE(exchangeBegin());
  }
  TEST_ASSERT_TRUE(exchangeBegin());  // після запису замок вільний
  exchangeEnd();
  TEST_ASSERT_EQUAL_INT(0, g_owner);
}

void test_gate_missed_when_reader_holds() {  // обмін тримає замок довше тайм-ауту → запис виконується без нього, лічильник missed
  resetModel();
  g_active = true;
  NvsGate::install(&kHooks);
  TEST_ASSERT_TRUE(exchangeBegin());
  { NvsGate::Scope s; TEST_ASSERT_FALSE(s.locked()); }
  exchangeEnd();
  TEST_ASSERT_EQUAL_UINT32(1, NvsGate::stats().missed);
  TEST_ASSERT_EQUAL_INT(0, g_unlockCalls);  // чужий замок не знімається
  TEST_ASSERT_EQUAL_INT(0, g_owner);
}

// 300 записів у перемішуванні з обмінами: перекриття (обмін і запис одночасно під замком) не трапляється.
void test_gate_no_overlap_between_exchange_and_write() {
  resetModel();
  g_active = true;
  NvsGate::install(&kHooks);
  int exchanges = 0, writes = 0;
  for (int i = 0; i < 300; i++) {
    if (i % 3 == 0) {  // читач тримає замок на час «обміну», запис у цей час не потрапляє всередину
      TEST_ASSERT_TRUE(exchangeBegin());
      exchanges++;
      exchangeEnd();
    }
    {
      NvsGate::Scope s;
      TEST_ASSERT_TRUE(s.locked());
      if (exchangeBegin()) { g_overlap++; exchangeEnd(); }  // не має вдатись
      writes++;
    }
  }
  TEST_ASSERT_EQUAL_INT(0, g_overlap);
  TEST_ASSERT_EQUAL_INT(300, writes);
  TEST_ASSERT_EQUAL_INT(100, exchanges);
  TEST_ASSERT_EQUAL_UINT32(300, NvsGate::stats().locked);
  TEST_ASSERT_EQUAL_UINT32(0, NvsGate::stats().missed);
  TEST_ASSERT_EQUAL_INT(g_lockCalls, g_unlockCalls);
}

// ---- LazySlot
struct Obj {
  int v;
  explicit Obj(int x = 7) : v(x) {}
  bool busy = false;
};

void test_lazy_acquire_drop_lifecycle() {
  const long live0 = g_live;
  LazySlot<Obj> s;
  TEST_ASSERT_FALSE(s.exists());
  TEST_ASSERT_TRUE(s.acquire(42));
  TEST_ASSERT_TRUE(s.exists());
  TEST_ASSERT_EQUAL_INT(42, s.get()->v);
  TEST_ASSERT_TRUE(s.acquire(1));  // повторний acquire — той самий обʼєкт
  TEST_ASSERT_EQUAL_INT(42, s.get()->v);
  TEST_ASSERT_EQUAL_INT(live0 + 1, g_live);
  TEST_ASSERT_TRUE(s.drop([](Obj&) { return true; }));
  TEST_ASSERT_FALSE(s.exists());
  TEST_ASSERT_EQUAL_INT(live0, g_live);
  TEST_ASSERT_TRUE(s.drop([](Obj&) { return true; }));  // порожній слот: ідемпотентно
}

void test_lazy_drop_refused_when_busy() {
  const long live0 = g_live;
  LazySlot<Obj> s;
  s.acquire();
  s.get()->busy = true;
  TEST_ASSERT_FALSE(s.drop([](Obj& o) { return !o.busy; }));
  TEST_ASSERT_TRUE(s.exists());
  s.get()->busy = false;
  TEST_ASSERT_TRUE(s.drop([](Obj& o) { return !o.busy; }));
  TEST_ASSERT_EQUAL_INT(live0, g_live);
}

void test_lazy_out_of_memory() {
  LazySlot<Obj> s;
  g_failAlloc = true;
  TEST_ASSERT_FALSE(s.acquire());
  TEST_ASSERT_FALSE(s.exists());
  g_failAlloc = false;
  TEST_ASSERT_TRUE(s.acquire());
  s.drop([](Obj&) { return true; });
}

void test_lazy_no_leak_100_cycles() {  // 100 перемикань USB → інше → USB: heap-обʼєктів не накопичується
  const long live0 = g_live;
  LazySlot<Obj> s;
  for (int i = 0; i < 100; i++) {
    TEST_ASSERT_TRUE(s.acquire(i));
    TEST_ASSERT_EQUAL_INT(i, s.get()->v);
    TEST_ASSERT_TRUE(s.drop([](Obj&) { return true; }));
  }
  TEST_ASSERT_EQUAL_INT(live0, g_live);
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_gate_inactive_no_lock);
  RUN_TEST(test_gate_active_locks_and_unlocks);
  RUN_TEST(test_gate_no_hooks_is_noop);
  RUN_TEST(test_gate_exchange_cannot_start_during_write);
  RUN_TEST(test_gate_missed_when_reader_holds);
  RUN_TEST(test_gate_no_overlap_between_exchange_and_write);
  RUN_TEST(test_lazy_acquire_drop_lifecycle);
  RUN_TEST(test_lazy_drop_refused_when_busy);
  RUN_TEST(test_lazy_out_of_memory);
  RUN_TEST(test_lazy_no_leak_100_cycles);
  return UNITY_END();
}
