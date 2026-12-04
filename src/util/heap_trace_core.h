#pragma once
#include <stdint.h>
#include <string.h>

// M9b/B. Діагностичний журнал виділень heap: чиста логіка (без Arduino/FreeRTOS), тестується в native.
// Мета — знайти, ХТО виділяє пам'ять у момент глобального мінімуму: кільце останніх виділень ≥ kMinBytes (розмір, задача, free ПІСЛЯ виділення) і
// «знімок» кільця на момент найнижчого free після виділення. Знімок друкує HeapPhase::watch поруч із рядком «новий min_free …».
// Лише env esp32dev_usb_heaptrace (HEAP_TRACE_BIG=1, DBG_CMDS). Статична памʼять: 2 × kN × 16 Б + службові ≈ 0,34 КБ.
namespace HeapTraceCore {

inline constexpr uint8_t  kN = 10;         // записів у кільці й у знімку
inline constexpr uint32_t kMinBytes = 64;  // менші виділення в кільце не потрапляють (але free після них враховується для мінімуму)

struct Entry {
  uint32_t ms;    // час виділення, мс
  uint32_t freeA; // вільно ПІСЛЯ виділення, Б
  uint16_t size;  // розмір, Б (обрізано до 65535)
  char name[6];   // перші 5 символів імені задачі ("isr", "?" — немає задачі)
};
static_assert(sizeof(Entry) == 16, "Entry має бути 16 Б");

class Core {
 public:
  // Викликати після кожного виділення. size — розмір запиту, freeAfter — free після нього.
  void note(uint32_t size, uint32_t freeAfter, const char* task, uint32_t ms) {
    if (size >= kMinBytes) {
      Entry& e = ring_[head_];
      e.ms = ms;
      e.freeA = freeAfter;
      e.size = (uint16_t)(size > 65535u ? 65535u : size);
      strncpy(e.name, task ? task : "?", sizeof e.name - 1);
      e.name[sizeof e.name - 1] = 0;
      head_ = (uint8_t)((head_ + 1) % kN);
      if (count_ < kN) count_++;
    }
    if (freeAfter < low_) {  // новий мінімум free після виділення: фіксуємо знімок кільця (від найстарішого до найновішого)
      low_ = freeAfter;
      snapN_ = count_;
      for (uint8_t i = 0; i < count_; i++) snap_[i] = ring_[(uint8_t)((head_ + kN - count_ + i) % kN)];
      fresh_ = true;
    }
  }

  // Якщо після останнього виклику зʼявився новий знімок — скопіювати його в out (до kN записів), повернути кількість; інакше 0.
  uint8_t takeSnapshot(Entry* out, uint32_t* lowFree) {
    if (!fresh_) return 0;
    fresh_ = false;
    for (uint8_t i = 0; i < snapN_; i++) out[i] = snap_[i];
    if (lowFree) *lowFree = low_;
    return snapN_;
  }

  uint32_t low() const { return low_; }
  void reset() { *this = Core(); }

 private:
  Entry ring_[kN] = {};
  Entry snap_[kN] = {};
  uint32_t low_ = 0xFFFFFFFFu;
  uint8_t head_ = 0, count_ = 0, snapN_ = 0;
  bool fresh_ = false;
};

}  // namespace HeapTraceCore
