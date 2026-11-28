#include "sources/usb_source.h"

#if ENABLE_USB_CH376

#include <new>

#include "core/app.h"
#include "usb/usb_volume.h"
#if DBG_CMDS
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif
#include "util/heap_phases.h"
#include "util/log.h"
#include "util/stall_watch.h"

namespace {
constexpr const char* TAG = "usbsrc";
#if DBG_CMDS
portMUX_TYPE s_pinMux = portMUX_INITIALIZER_UNLOCKED;  // охороняє impl_ (читає консоль, пише app) разом із взяттям піна
#endif

// Профіль USB для спільного SdSource; окремий тип лише щоб не світити профіль у заголовку.
class FileSrc final : public SdSource {
 public:
  FileSrc(UsbMedia& m, Mp3Player& d) : SdSource(m, d, kUsbProfile) {}
};
}  // namespace

#if DBG_CMDS
void UsbSource::setImpl(SdSource* p) {
  portENTER_CRITICAL(&s_pinMux);
  impl_ = p;
  portEXIT_CRITICAL(&s_pinMux);
}

SdSource* UsbSource::dbgPin() {
  portENTER_CRITICAL(&s_pinMux);
  SdSource* p = impl_;
  const bool ok = pins_.pin(p != nullptr);
  portEXIT_CRITICAL(&s_pinMux);
  return ok ? p : nullptr;
}

bool UsbSource::reap() {
  if (!zombie_) return true;
  if (!pins_.isFree()) return false;
  SdSource* z = zombie_;
  zombie_ = nullptr;
  delete z;
  UsbVolume::drop();
  HeapPhase::mark(HeapPhase::UsbClose);
  return true;
}
#endif

Res UsbSource::activate() {
#if DBG_CMDS
  if (!reap()) {  // консоль ще тримає попередній обʼєкт (DBG-команда зависла на виводі): нового не створюємо
    LOGE(TAG, "activate: попередній обʼєкт USB-джерела ще закріплено консоллю");
    return Res::BadState;
  }
#endif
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
#if DBG_CMDS
  setImpl(p);
#else
  impl_ = p;
#endif
  return p->activate();
}

void UsbSource::deactivate() {
  if (!impl_) return;
  impl_->deactivate();    // мʼют, зупинка скану/сесії, закриття тому й порту, звільнення кеша
  StallWatch::disarm();   // сторож тримає вказівник на обʼєкт
  SdSource* p = impl_;
#if DBG_CMDS
  setImpl(nullptr);  // після цього нові піни неможливі; уже взяті — завершуються самі (команди короткі)
  for (uint32_t t = 0; !pins_.isFree() && t < kDbgPinWaitMs; t++) vTaskDelay(1);
  if (!pins_.isFree()) {  // консоль усе ще тримає обʼєкт: знищимо відкладено (reap), а не під її руками
    LOGW(TAG, "deactivate: обʼєкт закріплено консольною DBG-командою, знищення відкладено");
    zombie_ = p;
    return;
  }
#else
  impl_ = nullptr;
#endif
  delete p;
  UsbVolume::drop();      // обʼєкт тому знищується, якщо нічого не відкрито
  HeapPhase::mark(HeapPhase::UsbClose);
}

bool UsbSource::dbg(SdSource::Dbg k, int arg) {
#if DBG_CMDS
  SdSource* p = dbgPin();  // M8: app може знищити обʼєкт у deactivate() між перевіркою й викликом
  if (!p) {
    LOGW(TAG, "DBG,usb,inactive (спершу SRC,usb)");
    return true;
  }
  const bool r = p->dbg(k, arg);
  dbgUnpin();
  return r;
#else
  (void)k;
  (void)arg;
  return true;  // реліз: DBG немає
#endif
}

#endif  // ENABLE_USB_CH376
