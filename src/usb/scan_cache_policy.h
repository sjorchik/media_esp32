#pragma once
#include <stdint.h>

#include "config.h"

#if ENABLE_USB_CH376

// M9b/B. Політика розміру кешу секторів під час скану USB. Чиста логіка (лише config.h): без heap, Arduino, FreeRTOS; тестується в native.
// Мета: глобальний min_free ≥ kUsbScanHeapReserve (8 КБ) на великій флешці у стресі з BT-телефоном; кеш скану тримає ще й запас kUsbScanBtSpike.
//   1) Початковий розмір — за вільним heap, але лише коли BT-лінк спокійний (інакше без кеша: реконект телефона під час скану дає пік ≈10–14 КБ).
//   2) Стискати кеш раніше, ніж heap дійде до резерву: при free < kShrinkBelow = kUsbScanHeapReserve + kUsbScanBtSpike + kUsbScanShrinkGuard.
//   3) Розширювати лише при спокійному BT не менше kUsbScanGrowCalmMs і з гістерезисом kUsbScanHeapHyst (вартість нового кешу вже врахована в pickSlots).
// Пік BT-реконекту ПЕРЕД відкриттям USB перечікує SdSource::openStep (kUsbBtQuietMs).
namespace ScanCachePolicy {

// Резерв, який кеш скану не має чіпати: поріг min_free + запас під підключення телефона (див. kUsbScanBtSpike у config.h).
inline constexpr uint32_t kReserve = kUsbScanHeapReserve + kUsbScanBtSpike;
// Нижче цього free кеш стискається (раніше за сам резерв на kUsbScanShrinkGuard).
inline constexpr uint32_t kShrinkBelow = kReserve + kUsbScanShrinkGuard;

// Найбільше число слотів (kUsbScanCacheSlots, /2, …, 0), після виділення якого free ≥ kUsbScanHeapReserve.
inline uint8_t pickSlots(uint32_t freeNow) {
  uint8_t s = kUsbScanCacheSlots;
  while (s > 0 && freeNow < kReserve + (uint32_t)s * 512u + kUsbScanCacheMetaBytes) s = (uint8_t)(s / 2);
  return s;
}

// Скільки слотів відкрити на старті скану. BT не спокійний → 0 (кеш «тінь» без даних).
inline uint8_t initialSlots(uint32_t freeNow, bool btCalm) { return btCalm ? pickSlots(freeNow) : 0; }

// Цільовий розмір кешу під час скану (cur — поточний). Повертає cur, якщо нічого міняти не треба.
inline uint8_t tuneTarget(uint8_t cur, uint32_t freeNow, bool btCalm, uint32_t calmForMs) {
  if (freeNow < kShrinkBelow) return cur > 2 ? (uint8_t)(cur / 2) : 0;  // стиснення (8→4→2→0)
  if (cur >= kUsbScanCacheSlots) return cur;
  if (!btCalm || calmForMs < kUsbScanGrowCalmMs) return cur;
  const uint8_t want = pickSlots(freeNow > kUsbScanHeapHyst ? freeNow - kUsbScanHeapHyst : 0);
  return want > cur ? want : cur;
}

}  // namespace ScanCachePolicy

#endif  // ENABLE_USB_CH376
