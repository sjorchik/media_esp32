#pragma once
#include <stdint.h>

// M9b. Політика повтору AudioOut::unmute(), коли мʼютекс не взято за kAudioUnmuteLockWaitMs. Чиста логіка (без Arduino/FreeRTOS), тестується в native.
// Модель: збій unmute → fail(now); цикл app кличе poll(now): Try (спробувати знову), None (рано/нічого не треба), GiveUp (ліміт вичерпано);
// успіх unmute → clear(); будь-який mute() → clear() (бажаний стан «замʼючено» скасовує повтор).
struct UnmuteRetry {
  enum class Act : uint8_t { None, Try, GiveUp };

  bool pending = false;  // true: unmute() не вдалось і ще не скасовано
  uint8_t tries = 0;     // скільки повторів уже зроблено
  uint32_t at = 0;       // час останнього збою/повтору, мс

  void fail(uint32_t now) {
    pending = true;
    at = now;
  }
  void clear() {
    pending = false;
    tries = 0;
  }
  Act poll(uint32_t now, uint8_t maxTries, uint32_t gapMs) {
    if (!pending) return Act::None;
    if ((uint32_t)(now - at) < gapMs) return Act::None;
    if (tries >= maxTries) {
      clear();
      return Act::GiveUp;
    }
    tries++;
    at = now;
    return Act::Try;
  }
};
