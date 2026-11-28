// Тести M8: закріплення обʼєкта на час DBG-команди (DbgPins) разом із LazySlot — модель виправлення use-after-free.
// Запуск: pio test -e native -f test_dbg_pin
#include <stdio.h>
#include <stdlib.h>
#include <unity.h>

#include <new>

#include "util/dbg_pin.h"
#include "util/lazy_slot.h"

static long g_live = 0;
void* operator new(size_t n) {
  void* p = malloc(n ? n : 1);
  if (!p) abort();
  g_live++;
  return p;
}
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  void* p = malloc(n ? n : 1);
  if (p) g_live++;
  return p;
}
void operator delete(void* p) noexcept { if (p) { g_live--; free(p); } }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { operator delete(p); }

void setUp() {}
void tearDown() {}

namespace {

struct Obj {
  int v;
  explicit Obj(int x = 1) : v(x) {}
};

// Модель UsbVolume: слот + лічильник пінів. «Замок» у моделі — послідовність викликів (без потоків).
struct Holder {
  LazySlot<Obj> slot;
  DbgPins pins;
  Obj* dbgPin() { return pins.pin(slot.exists()) ? slot.get() : nullptr; }  // консоль
  void dbgUnpin() { pins.unpin(); }
  bool drop() { return slot.drop([this](Obj&) { return pins.isFree(); }); }  // app, deactivate()
};

void test_pin_empty_slot_returns_null() {  // «inactive»: порожній слот — nullptr, пін не береться, обʼєкт не створюється
  Holder h;
  const long live0 = g_live;
  TEST_ASSERT_NULL(h.dbgPin());
  TEST_ASSERT_TRUE(h.pins.isFree());
  TEST_ASSERT_EQUAL_INT(live0, g_live);
  TEST_ASSERT_FALSE(h.slot.exists());
}

void test_pinned_object_survives_drop() {  // ядро виправлення: drop під час DBG-команди відмовляє, обʼєкт живий
  Holder h;
  h.slot.acquire(5);
  Obj* o = h.dbgPin();
  TEST_ASSERT_NOT_NULL(o);
  TEST_ASSERT_FALSE(h.drop());       // app намагається знищити — не виходить
  TEST_ASSERT_TRUE(h.slot.exists());
  TEST_ASSERT_EQUAL_INT(5, o->v);    // консоль далі читає валідний обʼєкт
  h.dbgUnpin();
  TEST_ASSERT_TRUE(h.drop());        // після відпускання — знищується
  TEST_ASSERT_FALSE(h.slot.exists());
  TEST_ASSERT_NULL(h.dbgPin());      // і нова команда бачить «inactive»
  TEST_ASSERT_EQUAL_INT(0, g_live);
}

void test_nested_pins() {
  Holder h;
  h.slot.acquire();
  TEST_ASSERT_NOT_NULL(h.dbgPin());
  TEST_ASSERT_NOT_NULL(h.dbgPin());
  TEST_ASSERT_EQUAL_UINT8(2, h.pins.count());
  h.dbgUnpin();
  TEST_ASSERT_FALSE(h.drop());
  h.dbgUnpin();
  TEST_ASSERT_TRUE(h.drop());
}

void test_unpin_never_underflows() {
  DbgPins p;
  p.unpin();
  p.unpin();
  TEST_ASSERT_TRUE(p.isFree());
  TEST_ASSERT_EQUAL_UINT8(0, p.count());
}

void test_pin_saturates() {  // 255 закріплень поспіль — далі відмова, а не переповнення в 0 (яке дозволило б знищення)
  DbgPins p;
  for (int i = 0; i < 255; i++) TEST_ASSERT_TRUE(p.pin(true));
  TEST_ASSERT_FALSE(p.pin(true));
  TEST_ASSERT_FALSE(p.isFree());
}

// Цикл «SRC,usb / DBG,usb,* / SRC,off» ×200: чергування app (acquire/drop) і консолі (pin/використання/unpin) у всіх порядках.
void test_cycles_no_leak_no_dangling() {
  Holder h;
  int seen = 0, inactive = 0;
  for (int i = 0; i < 200; i++) {
    TEST_ASSERT_TRUE(h.slot.acquire(i));       // SRC,usb
    Obj* o = (i % 4 == 0) ? h.dbgPin() : nullptr;   // консоль вклинюється до deactivate
    bool dropped = h.drop();                   // SRC,off
    if (o) {
      TEST_ASSERT_FALSE(dropped);
      TEST_ASSERT_EQUAL_INT(i, o->v);          // обʼєкт досі валідний
      seen++;
      h.dbgUnpin();
      TEST_ASSERT_TRUE(h.drop());
    } else {
      TEST_ASSERT_TRUE(dropped);
    }
    if (!h.dbgPin()) inactive++;               // після SRC,off: DBG,usb,inactive
  }
  TEST_ASSERT_EQUAL_INT(50, seen);
  TEST_ASSERT_EQUAL_INT(200, inactive);
  TEST_ASSERT_TRUE(h.pins.isFree());
  TEST_ASSERT_EQUAL_INT(0, g_live);
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_pin_empty_slot_returns_null);
  RUN_TEST(test_pinned_object_survives_drop);
  RUN_TEST(test_nested_pins);
  RUN_TEST(test_unpin_never_underflows);
  RUN_TEST(test_pin_saturates);
  RUN_TEST(test_cycles_no_leak_no_dangling);
  return UNITY_END();
}
