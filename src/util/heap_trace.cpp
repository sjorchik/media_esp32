#include "util/heap_trace.h"

#if DBG_CMDS && HEAP_TRACE_BIG && defined(ARDUINO)

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Обгортки навколо heap_caps_* (лінкер: -Wl,--wrap=heap_caps_malloc та інші, див. platformio.ini). Усе, що виділяється через malloc/new/calloc
// (newlib → heap_caps_malloc_default), pvPortMalloc (черги, мʼютекси, стеки задач → heap_caps_malloc) і прямі heap_caps_calloc/realloc,
// проходить тут. Обгортка НЕ виділяє памʼять, не логує і не бере мʼютексів (лише короткий spinlock): її можна кликати де завгодно, де дозволено malloc.
extern "C" {
void* __real_heap_caps_malloc(size_t size, uint32_t caps);
void* __real_heap_caps_malloc_default(size_t size);
void* __real_heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void* __real_heap_caps_realloc(void* p, size_t size, uint32_t caps);
void* __real_heap_caps_realloc_default(void* p, size_t size);
}

namespace {
HeapTraceCore::Core s_core;
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

inline const char* taskName() {
  if (xPortInIsrContext()) return "isr";
  if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) return "boot";
  return pcTaskGetName(nullptr);
}

inline void note(size_t size, const void* p) {
  if (!p) return;
  // free після виділення; heap_caps_get_free_size не бере блокувань (читає лічильники)
  const uint32_t fr = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
  const char* nm = taskName();
  const uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
  portENTER_CRITICAL_SAFE(&s_mux);
  s_core.note((uint32_t)size, fr, nm, ms);
  portEXIT_CRITICAL_SAFE(&s_mux);
}
}  // namespace

extern "C" {
void* __wrap_heap_caps_malloc(size_t size, uint32_t caps) {
  void* p = __real_heap_caps_malloc(size, caps);
  note(size, p);
  return p;
}
void* __wrap_heap_caps_malloc_default(size_t size) {
  void* p = __real_heap_caps_malloc_default(size);
  note(size, p);
  return p;
}
void* __wrap_heap_caps_calloc(size_t n, size_t size, uint32_t caps) {
  void* p = __real_heap_caps_calloc(n, size, caps);
  note(n * size, p);
  return p;
}
void* __wrap_heap_caps_realloc(void* old, size_t size, uint32_t caps) {
  void* p = __real_heap_caps_realloc(old, size, caps);
  note(size, p);
  return p;
}
void* __wrap_heap_caps_realloc_default(void* old, size_t size) {
  void* p = __real_heap_caps_realloc_default(old, size);
  note(size, p);
  return p;
}
}

uint8_t HeapTrace::take(HeapTraceCore::Entry* out, uint32_t* lowFree) {
  portENTER_CRITICAL(&s_mux);
  const uint8_t n = s_core.takeSnapshot(out, lowFree);
  portEXIT_CRITICAL(&s_mux);
  return n;
}

#endif
