#include "util/log.h"

#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "util/app_where.h"

namespace {
SemaphoreHandle_t s_mtx = nullptr;
volatile uint32_t s_dropped = 0;  // M9b/C: рядків відкинуто, бо мʼютекс UART0 не взято за kLogLockWaitMs

// M9b/C: було xSemaphoreTake(…, portMAX_DELAY) — будь-яка задача (зокрема app) могла стати за лог без межі. Тепер очікування обмежене;
// не взято → рядок відкидається, а при наступному успішному записі виводиться один рядок-лічильник. Без мʼютекса (до Log::begin) — як раніше.
bool lock() {
  if (!s_mtx) return true;
  APP_WHERE("log:lock");
  if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(kLogLockWaitMs)) == pdTRUE) return true;
  s_dropped = s_dropped + 1;
  return false;
}
void unlock() { if (s_mtx) xSemaphoreGive(s_mtx); }

// Лише під мʼютексом: якщо були відкинуті рядки — одним рядком повідомити скільки.
void flushDropped() {
  const uint32_t d = s_dropped;
  if (!d) return;
  s_dropped = 0;
  char nb[128];  // кирилиця в UTF-8 — по 2 байти; рядок ≈ 100 Б
  const int n = snprintf(nb, sizeof nb, "[%lu][W][log] відкинуто %u рядків (мʼютекс логу > %u мс)\n", (unsigned long)millis(), (unsigned)d,
                         (unsigned)kLogLockWaitMs);
  if (n > 0) Serial.write((const uint8_t*)nb, (size_t)(n < (int)sizeof nb ? n : (int)sizeof nb - 1));
}
}  // namespace

void Log::begin() {
  s_mtx = xSemaphoreCreateMutex();
  Serial.setRxBufferSize(kConsoleRxBuf);
  Serial.begin(kConsoleBaud);
}

void Log::logf(char level, const char* tag, const char* fmt, ...) {
  char buf[192];
  int n = snprintf(buf, sizeof buf, "[%lu][%c][%s] ", (unsigned long)millis(), level, tag);
  if (n < 0) return;
  if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
  va_list ap;
  va_start(ap, fmt);
  int m = vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
  va_end(ap);
  size_t len = (size_t)n + (m < 0 ? 0 : (size_t)m);
  if (len > sizeof buf - 2) len = sizeof buf - 2;
  buf[len++] = '\n';
  if (!lock()) return;
  flushDropped();
  Serial.write((const uint8_t*)buf, len);
  unlock();
}

void Log::line(const char* prefix, const char* text, size_t len) {
  if (!lock()) return;
  flushDropped();
  Serial.write((const uint8_t*)prefix, strlen(prefix));
  Serial.write((const uint8_t*)text, len);
  Serial.write((uint8_t)'\n');
  unlock();
}
