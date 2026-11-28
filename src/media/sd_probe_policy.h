#pragma once
#include <stdint.h>

// M8/5. Політика опитування картки SD, коли детектор вимкнено (kSdCardDetect = 0): ЧОМУ й КОЛИ пробувати, без SdFat і Arduino
// (чистий C++, тестується в native). Саму пробу (спроба монтування або читання сектора 0) виконує media/sd_media.cpp.
namespace SdProbe {

// Чи дозволено опитування зараз. Детектор увімкнено — політика не застосовується (true, поведінка як до M8/5).
// Без детектора: лише коли SD активне (src=sd) або src=off. Під BT/USB не опитуємо — не чіпаємо пік heap BT і USB-обмін.
inline bool mayProbe(bool detectOn, bool sdActive, bool srcOff) { return detectOn || sdActive || srcOff; }

// Розклад проб: наступна не раніше за nextAt; request() — позачергова (збій читання під час відтворення).
struct Sched {
  uint32_t nextAt = 0;
  bool urgent = false;
  bool due(uint32_t now) const { return urgent || (int32_t)(now - nextAt) >= 0; }
  void done(uint32_t now, uint32_t intervalMs) {
    nextAt = now + intervalMs;
    urgent = false;
  }
  void request() { urgent = true; }
};

// Пробу СЕКТОРА (змонтована картка) пропускаємо, якщо нещодавно було успішне читання (відтворення): картка явно жива, а SPI зайнятий.
// Позачергова проба активність ігнорує (читання щойно збійнуло).
inline bool skipForActivity(uint32_t now, uint32_t lastOkAt, uint32_t windowMs, bool urgent) {
  return !urgent && (uint32_t)(now - lastOkAt) < windowMs;
}

}  // namespace SdProbe
