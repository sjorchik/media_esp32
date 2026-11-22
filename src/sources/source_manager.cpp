#include "sources/source_manager.h"

#include <Arduino.h>
#if ENABLE_USB_CH376
#include "esp_heap_caps.h"
#include "usb/usb_presence.h"
#endif

#include "core/app.h"  // g_bt: BTPAIR/BTFORGET (M7a)
#include "core/device_state.h"
#include "core/events.h"
#include "storage/boot_guard_store.h"
#include "storage/settings_store.h"
#include "util/diag.h"
#include "util/heap_phases.h"
#include "util/log.h"

namespace {
constexpr const char* TAG = "src";
// M5c4b/Q7: носія для sd/usb немає (bt/off — не стосується)
bool mediaMissing(SrcId id) {
  return (id == SrcId::SD && !DeviceState::sd()) || (id == SrcId::USB && !DeviceState::usb());
}
// M4c1: фаза heap для активації джерела
HeapPhase::Phase actPhase(SrcId id) { return id == SrcId::BT ? HeapPhase::BtAct : id == SrcId::USB ? HeapPhase::UsbAct : HeapPhase::SdAct; }
}  // namespace

void SourceManager::begin(AudioOut* audio, ISource* bt, ISource* sd, ISource* usb) {
  audio_ = audio;
  src_[(int)SrcId::BT] = bt;
  src_[(int)SrcId::SD] = sd;
  src_[(int)SrcId::USB] = usb;
  for (int i = 1; i <= 3; i++) src_[i]->begin();
  Settings::Record st = {};
  if (SettingsStore::load(st) == SettingsStore::Load::Ok) {  // Bad/None → значення за замовчуванням (лог у сховищі)
    lastSaved_ = st.lastSrc;
    shuf_ = st.shuf != 0;
    rep_ = st.rep;  // STATE із ними піде першим publish() після READY (pubShuf_/pubRep_ ще за замовчуванням)
  }
  LOGI(TAG, "старт: src=off, shuf=%d rep=%u, останнє джерело в NVS: %s", shuf_ ? 1 : 0, (unsigned)rep_,
       srcName((SrcId)lastSaved_));
}

PlayState SourceManager::state() const {
  ISource* s = src_[(int)cur_];
  return s ? s->status().state : PlayState::Idle;
}

void SourceManager::saveLast(SrcId id) {
  lastSaved_ = (uint8_t)id;
  persist();
}

void SourceManager::persist() { SettingsStore::save(lastSaved_, shuf_ ? 1 : 0, rep_); }  // не змінилось → флеш не чіпаємо

void SourceManager::resumeLast() {
  if (BootGuard::protect()) {  // попередження вже виведено в BootGuard::init()
    LOGI(TAG, "AUTO_RESUME_SOURCE пропущено (режим захисту)");
    return;
  }
  if (lastSaved_ >= 1 && lastSaved_ <= 3) select((SrcId)lastSaved_);
}

void SourceManager::emitErr(Res r, const char* detail) { Events::err(resCode(r), detail); }

Res SourceManager::select(SrcId id) {
  if (id == cur_) {  // ідемпотентно
    LOGI(TAG, "джерело %s вже активне", srcName(id));
#if ENABLE_USB_CH376
    // M4c2: прапорець usb = присутність флешки, тож USB у idle (флешка без mp3, збій скану) теж пробує відкритися знову
    const bool usbIdle = id == SrcId::USB && src_[(int)id] && src_[(int)id]->status().state == PlayState::Idle;
#else
    const bool usbIdle = false;
#endif
    if (mediaMissing(id) || usbIdle) {  // Q7: кожна команда без носія → ERR,no_media (STATE не дублюється)
      ISource* s = src_[(int)id];
      if (s && s->retryMedia() == Res::Ok) {  // M4b4: USB — том з'явився (або скан уже йде): без ERR, STATE пошле publish
        publish(false);
        return Res::Ok;
      }
      emitErr(Res::NoMedia, nullptr);
      return Res::NoMedia;
    }
    return Res::Ok;
  }
  LOGI(TAG, "перемикання %s -> %s", srcName(cur_), srcName(id));
  const uint32_t t0 = millis();  // M4c1: тривалість перемикання (скан USB має переривалось швидко)
  audio_->mute();  // тиша до зупинки попереднього джерела
  ISource* prev = src_[(int)cur_];
  if (prev) {
    LOGI(TAG, "deactivate %s", srcName(cur_));
    HeapPhase::mark(HeapPhase::Deact);
    prev->deactivate();  // завершується до activate() нового (BT: AVRCP pause, прийом PCM вимкнено)
    HeapPhase::mark(HeapPhase::Deact);
  }
  const uint32_t tDeact = millis() - t0;
  // M4c2: очікування звільнення памʼяті BT перед відкриттям USB (≥ kUsbPreActivateFreeHeap, до kUsbPreActivateWaitMs) переїхало у
  // SdSource::openStep(): воно неблокуюче, STATE,usb,scan уже віддано, команди обробляються.
  cur_ = id;
  Res r = Res::Ok;
  ISource* nx = src_[(int)id];
  if (nx) {
    nx->setShuffle(shuf_);
    nx->setRepeat(rep_);
    LOGI(TAG, "activate %s", srcName(id));
    HeapPhase::mark(actPhase(id));
    r = nx->activate();
    HeapPhase::mark(actPhase(id));
  } else {
    LOGI(TAG, "src=off: DAC замʼючено");
  }
  if (id != SrcId::Off && (r == Res::Ok || r == Res::NoMedia)) saveLast(id);  // NoMedia: джерело лишається активним
  Diag::logHeap("src");
  Diag::logTasks();
  publish(false);
  if (r != Res::Ok) emitErr(r, nullptr);
  LOGI(TAG, "перемикання %s завершено за %u мс (deactivate %u мс)", srcName(id), (unsigned)(millis() - t0), (unsigned)tDeact);
  return r;
}

void SourceManager::publishNow() { publish(false); }

#if ENABLE_USB_CH376
// M4c2: фонова присутність флешки. BT активне і heap малий (BT з телефоном ≈17 КБ) — обмін з чіпом відкладається до виходу з BT.
void SourceManager::presenceTick(uint32_t nowMs) {
  // Heap потрібен лише для порога BT: поза BT не чіпаємо блокування купи щоітерації loop (аудіозадача алокує паралельно).
  const bool bt = cur_ == SrcId::BT;
  const uint32_t fr = bt ? (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT) : 0xFFFFFFFFu;
  UsbPresence::tick(nowMs, bt, fr);
  bool f = false;
  if (UsbPresence::takeChange(f)) {  // MEDIA лише при зміні (як для SD)
    DeviceState::setUsb(f);
    Events::media(DeviceState::sd(), f);
    LOGI(TAG, "MEDIA usb → %d (присутність флешки: %s)", f ? 1 : 0, usbPresName(UsbPresence::state()));
  }
}
#endif

void SourceManager::publish(bool force) {
  ISource* s = src_[(int)cur_];
  PlayState st = s ? s->status().state : PlayState::Idle;
  bool srcStateChanged = cur_ != pubSrc_ || st != pubState_;
  bool changed = force || srcStateChanged || shuf_ != pubShuf_ || rep_ != pubRep_;
  if (!changed) return;
  if (srcStateChanged && !force) {  // DAC звучить лише при state==play
    if (cur_ != SrcId::Off && st == PlayState::Play) audio_->unmute();
    else audio_->mute();
  }
  pubSrc_ = cur_;
  pubState_ = st;
  pubShuf_ = shuf_;
  pubRep_ = rep_;
  Events::state(cur_, st, shuf_, rep_);
}

void SourceManager::emitFullState() {
  publish(true);
  Events::media(DeviceState::sd(), DeviceState::usb());
  char name[33];
  DeviceState::btName(name, sizeof name);
  Events::bt(DeviceState::btConnected(), name);
  ISource* s = src_[(int)cur_];
  if (s) s->emitInfo();
}

void SourceManager::onMediaChanged() {
  Events::media(DeviceState::sd(), DeviceState::usb());
  ISource* s = src_[(int)cur_];
  if (s && (cur_ == SrcId::SD || cur_ == SrcId::USB)) {
    Res r = s->refreshMedia();
    if (r != Res::Ok) emitErr(r, nullptr);
  }
  publish(false);
}

void SourceManager::handle(const Cmd& c) {
  using proto::CmdId;
  switch (c.id) {
    case CmdId::Hello:
      Events::ready();
      emitFullState();
      return;
    case CmdId::Get:
      emitFullState();
      return;
    case CmdId::Src:
      select((SrcId)c.arg);
      return;
    case CmdId::Shuf:
      shuf_ = c.arg != 0;
      for (int i = 1; i <= 3; i++) src_[i]->setShuffle(shuf_);
      persist();
      publish(false);
      return;
    case CmdId::Rep:
      rep_ = (uint8_t)c.arg;
      for (int i = 1; i <= 3; i++) src_[i]->setRepeat(rep_);
      persist();
      publish(false);
      return;
    case CmdId::BtPair: {  // M7a: лише при src=bt; результат — подія BT,pairing,, підтверджень немає
      Res r = cur_ == SrcId::BT ? g_bt.pair() : Res::BadState;
      if (r != Res::Ok) emitErr(r, proto::cmdName(c.id));  // ERR,bad_state,BTPAIR (src≠bt або вже підключено)
      return;
    }
    case CmdId::BtForget:  // M7a: у будь-якому стані; результат — подія BT,disconnected,
      g_bt.forget();
      return;
    default:
      break;
  }

  ISource* s = src_[(int)cur_];
  if (!s) {  // src=off: команди керування не мають адресата
    emitErr(Res::BadState, proto::cmdName(c.id));
    return;
  }
  Res r = Res::Ok;
  switch (c.id) {
    case CmdId::Play: r = s->play(); break;
    case CmdId::Pause: r = s->pause(); break;
    case CmdId::Toggle: r = (s->status().state == PlayState::Play) ? s->pause() : s->play(); break;
    case CmdId::Stop: r = s->stop(); break;
    case CmdId::Next: r = s->next(); break;
    case CmdId::Prev: r = s->prev(); break;
    case CmdId::FNext: r = s->fnext(); break;
    case CmdId::FPrev: r = s->fprev(); break;
    default: break;
  }
  if (r != Res::Ok) emitErr(r, proto::cmdName(c.id));
  publish(false);
}

void SourceManager::loop(uint32_t nowMs) {
  for (int i = 1; i <= 3; i++) {  // фонові події неактивних джерел (BT: звʼязок, реконект)
    if ((SrcId)i != cur_ && src_[i]) src_[i]->idleLoop(nowMs);
  }
  ISource* s = src_[(int)cur_];
  if (s) s->loop(nowMs);
#if ENABLE_USB_CH376
  presenceTick(nowMs);
#endif
  publish(false);  // STATE після TRACK/FOLDER/META/TIME, які породив loop()
}




