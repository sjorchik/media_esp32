// M9b/B: Ch376BlockDev::cacheResize — пік heap при зміні розміру кешу секторів = max(старий, новий), а не сума; лічильники переносяться;
// провал виділення відновлює попередній розмір. Лічильник heap — перевизначені operator new/delete (лише в цьому тесті).
#include <stdint.h>
#include <stdlib.h>

#include <new>
#include <unity.h>

#include "usb/ch376_blockdev.h"
#include "usb/ch376_disk.h"
#include "usb/ch376_link.h"

namespace {
size_t g_live = 0, g_peak = 0, g_limit = (size_t)-1;  // g_limit: скільки байтів дозволено мати живими (емуляція нестачі heap)
struct Hdr { size_t n; size_t pad; };                  // 16 Б: зберігає розмір і вирівнює

struct NullLink : Ch376Link {
  void write(const uint8_t*, size_t) override {}
  bool readByte(uint8_t&, uint32_t) override { return false; }
  void flushRx() override {}
  bool setBaud(uint32_t) override { return true; }
  bool hasIntPin() const override { return false; }
  bool intLow() const override { return false; }
  bool hwReset() override { return false; }
  bool abortRequested() const override { return false; }
  void delayMs(uint32_t) override {}
  uint32_t nowUs() const override { return 0; }
};
}  // namespace

void* operator new(size_t n) {
  if (g_live + n > g_limit) throw std::bad_alloc();
  Hdr* h = (Hdr*)malloc(sizeof(Hdr) + n);
  if (!h) throw std::bad_alloc();
  h->n = n;
  g_live += n;
  if (g_live > g_peak) g_peak = g_live;
  return h + 1;
}
void* operator new[](size_t n) { return operator new(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  if (g_live + n > g_limit) return nullptr;
  Hdr* h = (Hdr*)malloc(sizeof(Hdr) + n);
  if (!h) return nullptr;
  h->n = n;
  g_live += n;
  if (g_live > g_peak) g_peak = g_live;
  return h + 1;
}
void* operator new[](size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void operator delete(void* p) noexcept {
  if (!p) return;
  Hdr* h = (Hdr*)p - 1;
  g_live -= h->n;
  free(h);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }

void setUp() { g_limit = (size_t)-1; }
void tearDown() {}

static void test_shrink_peak_is_max_not_sum() {
  NullLink l;
  Ch376Disk d(l);
  Ch376BlockDev bd(d);
  TEST_ASSERT_TRUE(bd.cacheOpen(8, 1));
  const size_t base = g_live;  // 8 слотів + службова частина
  g_peak = g_live;
  TEST_ASSERT_TRUE(bd.cacheResize(4, 1));
  TEST_ASSERT_EQUAL_UINT8(4, bd.cacheSlots());
  // пік при стисненні не вищий за початковий (старий звільнено ДО виділення нового); при старому порядку він був би base + 4·512 + службова
  TEST_ASSERT_TRUE_MESSAGE(g_peak <= base, "пік heap при стисненні перевищив початковий розмір кешу");
  TEST_ASSERT_TRUE(g_live < base);
}

static void test_stats_survive_resize() {
  NullLink l;
  Ch376Disk d(l);
  Ch376BlockDev bd(d);
  TEST_ASSERT_TRUE(bd.cacheOpen(8, 1));
  const SectorCacheStats* s = bd.cacheStats();
  TEST_ASSERT_NOT_NULL(s);
  const_cast<SectorCacheStats*>(s)->reqs = 123;
  const_cast<SectorCacheStats*>(s)->hits = 45;
  TEST_ASSERT_TRUE(bd.cacheResize(2, 1));
  TEST_ASSERT_EQUAL_UINT32(123, bd.cacheStats()->reqs);
  TEST_ASSERT_EQUAL_UINT32(45, bd.cacheStats()->hits);
  TEST_ASSERT_EQUAL_UINT8(2, bd.cacheSlots());
}

static void test_failed_grow_restores_previous_size() {
  NullLink l;
  Ch376Disk d(l);
  Ch376BlockDev bd(d);
  TEST_ASSERT_TRUE(bd.cacheOpen(2, 1));
  g_limit = g_live + 600;  // на 8 слотів місця немає (потрібно ≈4 КБ), на відкат до 2 — є після звільнення старого
  TEST_ASSERT_FALSE(bd.cacheResize(8, 1));
  TEST_ASSERT_EQUAL_UINT8(2, bd.cacheSlots());
  TEST_ASSERT_TRUE(bd.cacheOn());
}

static void test_resize_without_cache_does_not_leave_shadow() {
  NullLink l;
  Ch376Disk d(l);
  Ch376BlockDev bd(d);
  g_limit = g_live + 100;  // нічого не виділити
  TEST_ASSERT_FALSE(bd.cacheResize(4, 1));
  TEST_ASSERT_FALSE(bd.cacheOn());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_shrink_peak_is_max_not_sum);
  RUN_TEST(test_stats_survive_resize);
  RUN_TEST(test_failed_grow_restores_previous_size);
  RUN_TEST(test_resize_without_cache_does_not_leave_shadow);
  return UNITY_END();
}
