#include "util/heap_phases.h"

#if !defined(ARDUINO) || DBG_CMDS  // M8: у релізі модуль порожній (RAM −0,13 КБ, без heap_caps у гарячих шляхах)

#ifdef ARDUINO
#include <esp_heap_caps.h>
#include <Arduino.h>
#include <esp_system.h>
#include <stdio.h>

#include "util/heap_trace.h"
#include "util/log.h"
#endif

#ifdef ARDUINO
#if ENABLE_USB_CH376
static inline uint32_t millis32() { return (uint32_t)millis(); }
#endif
#endif

namespace {
HeapPhase::Rec s_rec[HeapPhase::kN] = {};
bool s_init = false;

void ensureInit() {
  if (s_init) return;
  for (auto& r : s_rec) r = HeapPhase::Rec{0, 0xFFFFFFFFu, 0xFFFFFFFFu};
  s_init = true;
}
}  // namespace

const char* HeapPhase::name(Phase p) {
  switch (p) {
    case SdAct: return "sd-act";
    case BtAct: return "bt-act";
    case UsbAct: return "usb-act";
    case UsbDrv: return "usb-drv";
    case UsbVol: return "usb-vol";
    case ScanStart: return "scan-start";
    case ScanPeak: return "scan-peak";
    case ScanEnd: return "scan-end";
    case Play: return "play";
    case Deact: return "deact";
    case UsbClose: return "usb-close";
    case UsbOpenBegin: return "usb-obegin";
    case UsbOpenStep: return "usb-ostep";
    case ScanRoot: return "scan-root";
    case ScanDir: return "scan-dir";
    case ScanLfn: return "scan-lfn";
    case ScanCache: return "scan-cache";
    default: return "?";
  }
}

void HeapPhase::record(Phase p, uint32_t freeB, uint32_t largestB) {
  if (p >= kN) return;
  ensureInit();
  Rec& r = s_rec[p];
  r.n++;
  if (freeB < r.minFree) r.minFree = freeB;
  if (largestB < r.minLargest) r.minLargest = largestB;
}

const HeapPhase::Rec& HeapPhase::get(Phase p) {
  ensureInit();
  return s_rec[p < kN ? p : 0];
}

void HeapPhase::reset() {
  s_init = false;
  ensureInit();
}

#ifdef ARDUINO
#if ENABLE_USB_CH376
namespace {
HeapPhase::Phase s_lastPh = HeapPhase::SdAct;
uint32_t s_lastPhMs = 0, s_wAt = 0, s_wMin = 0xFFFFFFFFu;
}  // namespace
#endif
void HeapPhase::mark(Phase p) {
#if ENABLE_USB_CH376
  s_lastPh = p;
  s_lastPhMs = millis32();
#endif
  record(p, (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT), (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

void HeapPhase::print() {
  ensureInit();
  LOGI("heap", "фази: мінімум free/largest від останнього скидання; глобальний min_free (від старту) = %u", (unsigned)esp_get_minimum_free_heap_size());
  for (int i = 0; i < kN; i++) {
    const Rec& r = s_rec[i];
    if (!r.n) LOGI("heap", "  %-10s замірів 0", name((Phase)i));
    else LOGI("heap", "  %-10s замірів %u, мін. free %u, мін. largest %u", name((Phase)i), (unsigned)r.n, (unsigned)r.minFree, (unsigned)r.minLargest);
  }
}

#if ENABLE_USB_CH376
void HeapPhase::printCaps(const char* label, const char* ctx) {
  const uint32_t caps[2] = {MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL};
  const char* nm[2] = {"8BIT", "INTERNAL"};
  char line[200];
  size_t n = 0;
  line[0] = 0;
  for (int i = 0; i < 2; i++) {
    multi_heap_info_t in;
    heap_caps_get_info(&in, caps[i]);
    n += snprintf(line + n, sizeof line - n, "%s%s total=%u largest=%u min=%u blocks=%u", i ? " | " : "", nm[i], (unsigned)in.total_free_bytes,
                  (unsigned)in.largest_free_block, (unsigned)in.minimum_free_bytes, (unsigned)in.free_blocks);
  }
  LOGI("heap", "caps[%s] %s | %s", label ? label : "-", ctx ? ctx : "", line);
}

void HeapPhase::watch(uint32_t nowMs, const char* ctx) {
  if ((uint32_t)(nowMs - s_wAt) < 100) return;
  s_wAt = nowMs;
  const uint32_t mn = (uint32_t)esp_get_minimum_free_heap_size();
  if (s_wMin == 0xFFFFFFFFu) s_wMin = mn;
  if (mn + 256 > s_wMin) return;
  int32_t ago = (int32_t)(nowMs - s_lastPhMs);  // фаза могла бути відмічена вже після «now» поточної ітерації
  if (ago < 0) ago = 0;
  LOGI("heap", "новий min_free %u (було %u); %s; остання фаза %s %u мс тому", (unsigned)mn, (unsigned)s_wMin, ctx ? ctx : "", name(s_lastPh),
       (unsigned)ago);
  s_wMin = mn;
#if HEAP_TRACE_BIG
  {  // M9b/B: хто виділяв перед найнижчим free (знімок кільця виділень ≥ 64 Б; найстаріше → найновіше)
    HeapTraceCore::Entry t[HeapTraceCore::kN];
    uint32_t lowFree = 0;
    const uint8_t n = HeapTrace::take(t, &lowFree);
    for (uint8_t i = 0; i < n; i++)
      LOGI("heap", "  trace %u/%u: +%u мс розмір %u Б, free після %u Б, задача %s", (unsigned)(i + 1), (unsigned)n, (unsigned)t[i].ms, (unsigned)t[i].size,
           (unsigned)t[i].freeA, t[i].name);
    if (n) LOGI("heap", "  trace: найнижчий free після виділення %u Б", (unsigned)lowFree);
  }
#endif
}
#endif
#endif

#endif  // !ARDUINO || DBG_CMDS

