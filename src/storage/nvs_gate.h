#pragma once
#include <stdint.h>

#include "config.h"

#if ENABLE_USB_CH376

// M4c3. Єдина точка, через яку проходять усі записи NVS (NvsStore::put*/remove: налаштування set_v1, резюме rsm_*, boot_crash, BT-ключі).
// Запис у флеш зупиняє кеш інструкцій: UART-обмін із CH376S на 2 Мбод у цей час губить байти (FIFO 128 Б ≈ 0,6 мс). Тому, поки USB-сеанс
// відкривається/відкритий, запис береться під замок USB-тому: обмін із чіпом не стартує під час запису, а запис — під час обміну.
// Модуль чистий (без Arduino/FreeRTOS): замок і ознаку «USB активний» дає USB-шар через Hooks; тестується в native.
namespace NvsGate {

struct Hooks {
  bool (*active)();             // чи потрібен замок зараз (USB-сеанс відкривається або відкритий)
  bool (*lock)(uint32_t ms);    // узяти замок USB-тому (рекурсивний), не довше ms
  void (*unlock)();
};

void install(const Hooks* h);   // nullptr — зняти (USB вимкнено)

struct Stats {
  uint32_t writes;   // усього записів, що пройшли через Scope
  uint32_t locked;   // з них під замком USB
  uint32_t missed;   // замок не отримано за kNvsGateWaitMs: запис виконано без нього (діагностика, DBG,heap,caps не потрібен)
};
const Stats& stats();
void resetStats();

// RAII: на час запису. Створюється ПЕРЕД мʼютексом NVS (порядок замків: USB → NVS), знищується після запису.
class Scope {
 public:
  Scope();
  ~Scope();
  bool locked() const { return got_; }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  bool got_ = false;
};

}  // namespace NvsGate

#endif  // ENABLE_USB_CH376
