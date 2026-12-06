#pragma once
#include <stdint.h>

#include "config.h"
#include "core/types.h"

struct SourceStatus {
  PlayState state;
  uint32_t posS;
  uint32_t durS;   // 0 якщо невідома
};

// Інтерфейс джерела. Усі методи викликаються лише з задачі app (loopTask).
class ISource {
 public:
  virtual ~ISource() {}
  virtual SrcId id() const = 0;
  virtual bool begin() = 0;               // одноразова ініціалізація
  virtual Res activate() = 0;             // NoMedia → джерело лишається активним у idle
  virtual void deactivate() = 0;          // повертається, коли джерело повністю зупинене
  virtual Res play() = 0;
  virtual Res pause() = 0;
  virtual Res stop() = 0;
  virtual Res next() = 0;
  virtual Res prev() = 0;
  virtual Res fnext() = 0;
  virtual Res fprev() = 0;
  virtual Res playFile(uint16_t n) { (void)n; return Res::BadState; }  // M11c1: PLAYFILE (n = глобальний номер з 1); типово BadState, sd/usb перевизначать у c2
  virtual void setRepeat(uint8_t mode) = 0;
  virtual void setShuffle(bool on) = 0;
  virtual void setScope(bool folderOnly) {}  // M7b: 1 = навігація лише в папці поточного треку; для bt/заглушки без ефекту
  virtual SourceStatus status() const = 0;
  virtual void loop(uint32_t nowMs) = 0;  // викликається щоітерації app, коли джерело активне
  virtual void idleLoop(uint32_t) {}      // щоітерації, коли джерело НЕактивне (фонові події)
  virtual void emitInfo() = 0;            // TRACK, FOLDER, META, TIME для GET/HELLO
  virtual Res refreshMedia() { return Res::Ok; }  // після зміни носіїв
  // M4b4: повторне SRC для вже активного джерела без носія. Ok — носій знайдено, скан розпочато (менеджер пошле STATE);
  // NoMedia — як раніше (лише ERR,no_media). Типово NoMedia: SD/BT/заглушка не змінюються. USB пробує відкрити том знову (виявлення — M4c).
  virtual Res retryMedia() { return Res::NoMedia; }
#if ENABLE_USB_CH376
  // M4c1: джерело просить app не чекати чергу команд 10 мс між порціями (триває скан USB). Черга обслуговується щоітерації як і раніше.
  virtual bool wantsFastLoop() const { return false; }
#endif
};

