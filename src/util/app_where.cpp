#include "util/app_where.h"

#if DBG_CMDS

#include <stdio.h>

#include "util/clock.h"

#ifdef ARDUINO
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace {
using namespace AppWhere;

struct State {
  const char* lbl[kDepth] = {};
  uint32_t t0[kDepth] = {};
  volatile uint8_t n = 0;          // активних міток
  uint8_t over = 0;                // скільки Scope не влізло в стек (вони не позначаються й не знімаються)
  const char* worstWhere = nullptr;
  uint32_t worstMs = 0;
};
State s_st;

#ifdef ARDUINO
TaskHandle_t s_app = nullptr;
inline bool onApp() { return s_app && xTaskGetCurrentTaskHandle() == s_app; }
#else
inline bool onApp() { return true; }
#endif
}  // namespace

void AppWhere::bindCurrentTask() {
#ifdef ARDUINO
  s_app = xTaskGetCurrentTaskHandle();
#endif
}

void AppWhere::reset() { s_st = State{}; }

AppWhere::Scope::Scope(const char* label) : label_(label), t0_(0), on_(false) {
  if (!onApp()) return;
  const uint8_t n = s_st.n;
  if (n >= kDepth) {  // глибше не відстежуємо; верхні мітки лишаються точними
    s_st.over++;
    return;
  }
  t0_ = nowMs();
  s_st.lbl[n] = label;
  s_st.t0[n] = t0_;
  s_st.n = (uint8_t)(n + 1);
  on_ = true;
}

AppWhere::Scope::~Scope() {
  if (!onApp()) return;
  if (!on_) {  // мітка не влізла в стек: знімаємо лише лічильник переповнення
    if (s_st.over) s_st.over--;
    return;
  }
  const uint32_t d = nowMs() - t0_;
  if (d > s_st.worstMs) {
    s_st.worstMs = d;
    s_st.worstWhere = label_;
  }
  if (s_st.n) s_st.n = (uint8_t)(s_st.n - 1);
}

AppWhere::Snap AppWhere::snapshot(uint32_t now) {
  Snap r = {};
  uint8_t n = s_st.n;
  if (n > kDepth) n = kDepth;
  r.depth = n;
  for (uint8_t i = 0; i < n; i++) {  // [0] — найглибша
    const uint8_t k = (uint8_t)(n - 1 - i);
    r.where[i] = s_st.lbl[k];
    r.sinceMs[i] = (uint32_t)(now - s_st.t0[k]);
  }
  r.worstWhere = s_st.worstWhere;
  r.worstMs = s_st.worstMs;
  return r;
}

size_t AppWhere::format(const Snap& s, char* out, size_t cap) {
  if (!out || !cap) return 0;
  out[0] = 0;
  size_t n = 0;
  if (!s.depth) {
    n = (size_t)snprintf(out, cap, "app: активних міток нема");
  } else {
    n = (size_t)snprintf(out, cap, "app у %s %u мс", s.where[0] ? s.where[0] : "?", (unsigned)s.sinceMs[0]);
    for (uint8_t i = 1; i < s.depth && n < cap; i++)
      n += (size_t)snprintf(out + n, cap - n, " (< %s %u мс)", s.where[i] ? s.where[i] : "?", (unsigned)s.sinceMs[i]);
  }
  if (n >= cap) n = cap - 1;
  return n;
}

#endif  // DBG_CMDS
