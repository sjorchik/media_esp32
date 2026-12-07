#pragma once
#include "config.h"

#if ENABLE_USB_CH376

#include "media/usb_media.h"
#include "sources/sd_source.h"
#include "util/dbg_pin.h"

// M4b4. USB-джерело: ті самі скан, плейлист, навігація, shuffle, резюме й помилки, що в SD (SdSource), але з профілем kUsbProfile
// (STATE,usb; резюме rsm_usb із серійним номером тому; слот рівня usb; том відкриває activate() і закриває deactivate()).
// M4c3: «лінивий» власник. Сам SdSource (≈1 КБ: Playlist, Scanner, історія, shuffle) і UsbVolume (≈0,35 КБ) живуть на heap лише поки
// джерело USB активне: activate() створює, deactivate() знищує (після звільнення тому, порту, кеша й сторожа). Постійна статика —
// лише цей клас (≈24 Б). Стан між активаціями не зберігається (скан і так починається заново; shuffle/repeat зберігає holder).
// DBG: DBG,usb,vscan | vlist[,N] | vtagn,<n> → dbg(Dbg::Scan|List|Tag); DBG,nav|shuf|resume|decode для активного USB.
class UsbSource final : public ISource {
 public:
  UsbSource(UsbMedia& media, Mp3Player& dec) : media_(media), dec_(dec) {}
  SrcId id() const override { return SrcId::USB; }
  bool begin() override { return true; }  // обʼєкт створює activate()
  Res activate() override;
  void deactivate() override;
  Res play() override { return impl_ ? impl_->play() : Res::BadState; }
  Res pause() override { return impl_ ? impl_->pause() : Res::BadState; }
  Res stop() override { return impl_ ? impl_->stop() : Res::BadState; }
  Res next() override { return impl_ ? impl_->next() : Res::BadState; }
  Res prev() override { return impl_ ? impl_->prev() : Res::BadState; }
  Res fnext() override { return impl_ ? impl_->fnext() : Res::BadState; }
  Res fprev() override { return impl_ ? impl_->fprev() : Res::BadState; }
  Res playFile(uint16_t n) override { return impl_ ? impl_->playFile(n) : Res::BadState; }  // M11c2b
  void setRepeat(uint8_t mode) override {
    rep_ = mode <= 2 ? mode : 0;
    if (impl_) impl_->setRepeat(rep_);
  }
  void setShuffle(bool on) override {
    shuf_ = on;
    if (impl_) impl_->setShuffle(on);
  }
  void setScope(bool folderOnly) override {  // M7b: значення живе в обгортці, бо impl_ існує лише поки джерело активне
    scope_ = folderOnly;
    if (impl_) impl_->setScope(folderOnly);
  }
  SourceStatus status() const override { return impl_ ? impl_->status() : SourceStatus{PlayState::Idle, 0, 0}; }
  void loop(uint32_t nowMs) override {
    if (impl_) impl_->loop(nowMs);
  }
  void idleLoop(uint32_t nowMs) override {
#if DBG_CMDS
    reap();  // M8: відкладене знищення обʼєкта, який консоль тримала закріпленим у момент deactivate()
#endif
    if (impl_) impl_->idleLoop(nowMs);
  }
  void emitInfo() override {
    if (impl_) impl_->emitInfo();
  }
  Res refreshMedia() override { return impl_ ? impl_->refreshMedia() : Res::Ok; }
  Res retryMedia() override { return impl_ ? impl_->retryMedia() : Res::NoMedia; }
  bool wantsFastLoop() const override { return impl_ && impl_->wantsFastLoop(); }

  // DBG (консоль): без активного USB — повідомлення в лог (true = «прийнято»).
  bool dbg(SdSource::Dbg k, int arg);
  // Файлове джерело, поки USB активне; інакше nullptr. Лише для app-задачі: консоль цим вказівником користуватись НЕ може
  // (app знищує обʼєкт у deactivate()) — для неї dbgPin()/dbgUnpin().
  SdSource* impl() { return impl_; }
#if DBG_CMDS
  // M8: закріплення файлового джерела на час консольної DBG-команди (виправлення use-after-free). nullptr — USB неактивне.
  // Кожен успішний dbgPin() — парний dbgUnpin(). deactivate() не знищує закріплений обʼєкт: чекає до kDbgPinWaitMs, далі знищить
  // відкладено (reap() з idleLoop/activate). Лише діагностичні збірки: у релізі DBG немає й цього коду немає.
  SdSource* dbgPin();
  void dbgUnpin() { pins_.unpin(); }
#endif
 private:
  UsbMedia& media_;
  Mp3Player& dec_;
  SdSource* impl_ = nullptr;  // heap: від activate() до deactivate()
#if DBG_CMDS
  void setImpl(SdSource* p);  // зміна impl_ — під тією ж критичною секцією, що й dbgPin()
  bool reap();                // true — відкладеного обʼєкта немає (знищено зараз або й не було)
  DbgPins pins_;
  SdSource* zombie_ = nullptr;  // деактивований, але ще закріплений консоллю: знищується, коли піни відпущено
#endif
  bool shuf_ = false;
  bool scope_ = false;  // M7b
  uint8_t rep_ = 0;
};

#endif  // ENABLE_USB_CH376

