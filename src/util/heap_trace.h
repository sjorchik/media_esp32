#pragma once
#include "config.h"

// M9b/B. Увімкнення діагностичного журналу виділень: лише DBG_CMDS і лише env esp32dev_usb_heaptrace (-DHEAP_TRACE_BIG=1 + -Wl,--wrap=…).
#ifndef HEAP_TRACE_BIG
#define HEAP_TRACE_BIG 0
#endif

#if DBG_CMDS && HEAP_TRACE_BIG && defined(ARDUINO)
#include "util/heap_trace_core.h"
namespace HeapTrace {
// Забрати новий знімок (див. HeapTraceCore::Core::takeSnapshot). Викликається з app (HeapPhase::watch), не з malloc.
uint8_t take(HeapTraceCore::Entry* out, uint32_t* lowFree);
}  // namespace HeapTrace
#endif
