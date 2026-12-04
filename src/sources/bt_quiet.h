#pragma once
#include <stdint.h>

// M9b/B. Чиста логіка «BT-лінк тихий»: не busy (conn/connecting) і від останньої події зʼєднання минуло ≥ quietMs.
// До першої події (seen == false) лінк вважається тихим. Різниця часу — беззнакова (переповнення millis() безпечне).
// Використання: SdSource::openStep перед відкриттям USB після BT (kUsbBtQuietMs), див. config.h.
namespace BtQuiet {
inline bool quiet(bool busy, bool seen, uint32_t lastEvtMs, uint32_t nowMs, uint32_t quietMs) {
  return !busy && (!seen || (uint32_t)(nowMs - lastEvtMs) >= quietMs);
}
}  // namespace BtQuiet
