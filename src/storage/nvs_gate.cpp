#include "storage/nvs_gate.h"

#include "util/app_where.h"

#if ENABLE_USB_CH376

namespace {
const NvsGate::Hooks* s_h = nullptr;
NvsGate::Stats s_st{};
}  // namespace

void NvsGate::install(const Hooks* h) { s_h = h; }

const NvsGate::Stats& NvsGate::stats() { return s_st; }

void NvsGate::resetStats() { s_st = Stats{}; }

NvsGate::Scope::Scope() {
  s_st.writes++;
  if (!s_h || !s_h->active || !s_h->lock || !s_h->active()) return;
  APP_WHERE("nvs:usb_gate");  // M9b/C: очікування замка USB-тому (обмежене kUsbLockWaitMs)
  got_ = s_h->lock(kUsbLockWaitMs);
  if (got_) s_st.locked++;
  else s_st.missed++;  // читач завис довше kUsbLockWaitMs: втрата запису гірша за можливий збій читання — пишемо без замка
}

NvsGate::Scope::~Scope() {
  if (got_ && s_h && s_h->unlock) s_h->unlock();
}

#endif  // ENABLE_USB_CH376

