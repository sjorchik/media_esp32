#pragma once
#include <stdint.h>

// M8. Закріплення (pin) обʼєкта на час консольної DBG-команди. Консоль працює в іншій задачі, ніж app, а app знищує обʼєкти USB
// (UsbSource::impl_, UsbVolume у LazySlot) у deactivate(). Консоль перед використанням закріплює обʼєкт, app не знищує закріплений.
// Атомарність «перевірка наявності + інкремент» (pin) відносно «перевірка пінів + знищення» (isFree + delete) забезпечує ВИКЛИКАЧ
// одним і тим самим замком (UsbVolume — його мʼютекс; UsbSource — критична секція). unpin() — лише атомарний декремент, замка не потребує
// (щоб відпускання піна ніколи не могло «застрягнути»). Чистий C++ без залежностей, тестується в native. 4 байти статичної памʼяті
// (32-біт лічильник: Xtensa має апаратні 32-бітні атомики, вужчі типи пішли б у бібліотечні виклики).
class DbgPins {
 public:
  // Викликати під замком власника. exists = обʼєкт зараз є. true — пін взято (обовʼязково парний unpin).
  bool pin(bool exists) {
    if (!exists || n_ >= kMax) return false;
    __atomic_fetch_add(&n_, (uint32_t)1, __ATOMIC_SEQ_CST);
    return true;
  }
  void unpin() {
    uint32_t v = __atomic_load_n(&n_, __ATOMIC_SEQ_CST);
    while (v && !__atomic_compare_exchange_n(&n_, &v, (uint32_t)(v - 1), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    }
  }
  bool isFree() const { return __atomic_load_n(&n_, __ATOMIC_SEQ_CST) == 0; }
  uint32_t count() const { return __atomic_load_n(&n_, __ATOMIC_SEQ_CST); }

 private:
  static constexpr uint32_t kMax = 255;  // насичення: переповнення в 0 дозволило б знищити закріплений обʼєкт
  uint32_t n_ = 0;
};
