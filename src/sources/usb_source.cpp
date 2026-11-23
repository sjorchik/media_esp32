#include "sources/usb_source.h"

#if ENABLE_USB_CH376

#include <new>

#include "core/app.h"
#include "usb/usb_volume.h"
#include "util/heap_phases.h"
#include "util/log.h"
#include "util/stall_watch.h"

namespace {
constexpr const char* TAG = "usbsrc";

// Профіль USB для спільного SdSource; окремий тип лише щоб не світити профіль у заголовку.
class FileSrc final : public SdSource {
 public:
  FileSrc(UsbMedia& m, Mp3Player& d) : SdSource(m, d, kUsbProfile) {}
};
}  // namespace

Res UsbSource::activate() {
  if (impl_) return impl_->activate();  // не очікується (менеджер ідемпотентний), але безпечно
  if (!UsbVolume::acquire()) {
    LOGE(TAG, "activate: немає памʼяті для UsbVolume");
    return Res::BadState;
  }
  FileSrc* p = new (std::nothrow) FileSrc(media_, dec_);
  if (!p) {
    LOGE(TAG, "activate: немає памʼяті для USB-джерела");
    UsbVolume::drop();
    return Res::BadState;
  }
  p->begin();  // як при старті: історія shuffle, спільний декодер → читач USB, початковий poll носія
  p->setShuffle(shuf_);
  p->setScope(scope_);
  p->setRepeat(rep_);
  impl_ = p;
  return p->activate();
}

void UsbSource::deactivate() {
  if (!impl_) return;
  impl_->deactivate();    // мʼют, зупинка скану/сесії, закриття тому й порту, звільнення кеша
  StallWatch::disarm();   // сторож тримає вказівник на обʼєкт
  SdSource* p = impl_;
  impl_ = nullptr;
  delete p;
  UsbVolume::drop();      // обʼєкт тому знищується, якщо нічого не відкрито
  HeapPhase::mark(HeapPhase::UsbClose);
}

bool UsbSource::dbg(SdSource::Dbg k, int arg) {
  SdSource* p = impl_;
  if (!p) {
    LOGW(TAG, "DBG: USB-джерело не активне (спершу SRC,usb)");
    return true;
  }
  return p->dbg(k, arg);
}

#endif  // ENABLE_USB_CH376
