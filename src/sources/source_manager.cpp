#include "sources/source_manager.h"

#include <Arduino.h>
#if ENABLE_USB_CH376
#include "esp_heap_caps.h"
#include "usb/usb_presence.h"
#endif

#include "core/app.h"  // g_bt: BTPAIR/BTFORGET (M7a)
#include "core/device_state.h"
#include "core/events.h"
#include "proto/link.h"          // M11c2a: кадр сторінки LIST/FLIST → lo-черга TX
#include "proto/list_page.h"
#include "sources/autostart_core.h"
#include "sources/usb_hotplug_policy.h"  // M11f: автовідкриття USB при вставленні (чиста політика)
#include "storage/boot_guard_store.h"
#include "storage/settings_store.h"
#include "util/app_where.h"
#include "util/diag.h"
#include "util/heap_phases.h"
#include "util/log.h"

namespace {
constexpr const char* TAG = "src";
// M5c4b/Q7: носія для sd/usb немає (bt/off — не стосується)
bool mediaMissing(SrcId id) {
  return (id == SrcId::SD && !DeviceState::sd()) || (id == SrcId::USB && !DeviceState::usb());
}
// M7b: чи дозволено відкривати USB при автостарті: у збірці з CH376 — присутність невідома/є, інакше — прапорець MEDIA
bool usbMayOpen() {
#if ENABLE_USB_CH376
  return UsbPresence::mayOpen();
#else
  return DeviceState::usb();
#endif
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
    scope_ = st.scope != 0;          // M7b: для запису v1 — типові (міграція в Settings::parse)
    autostart_ = st.autostart != 0;
    if (st.version < Settings::kVersion) {  // M7b: одноразова міграція v1 → v2 (SHUF/REP збережено)
      LOGI(TAG, "налаштування v%u → v%u: scope=%d autostart=%d (типові)", (unsigned)st.version, (unsigned)Settings::kVersion,
           scope_ ? 1 : 0, autostart_ ? 1 : 0);
      persist();
    }
  }
  LOGI(TAG, "старт: src=off, shuf=%d rep=%u scope=%d autostart=%d, останнє джерело в NVS: %s", shuf_ ? 1 : 0, (unsigned)rep_,
       scope_ ? 1 : 0, autostart_ ? 1 : 0, srcName((SrcId)lastSaved_));
}

PlayState SourceManager::state() const {
  ISource* s = src_[(int)cur_];
  return s ? s->status().state : PlayState::Idle;
}

void SourceManager::saveLast(SrcId id) {
  lastSaved_ = (uint8_t)id;
  persist();
}

void SourceManager::persist() { SettingsStore::save(lastSaved_, shuf_ ? 1 : 0, rep_, scope_ ? 1 : 0, autostart_ ? 1 : 0); }  // не змінилось → флеш не чіпаємо

// M7b: автостарт за NVS-прапорцем AUTOSTART. Рішення — Autostart::decide (чиста логіка). Відмова (немає носія, USB не відкрився,
// порожній носій) — тиха: лише лог, без ERR; src лишається/повертається в off. Останнє джерело в NVS не чіпається.
void SourceManager::resumeLast() {
  Autostart::Env e = {autostart_, BootGuard::protect(), lastSaved_, DeviceState::sd(), usbMayOpen()};
  const Autostart::Verdict v = Autostart::decide(e);
  LOGI(TAG, "автостарт: %s (останнє джерело: %s)", Autostart::verdictName(v), srcName((SrcId)lastSaved_));
  if (v != Autostart::Verdict::Start) return;  // для режиму захисту попередження вже виведено в BootGuard::init()
  asPending_ = true;
  Events::quietNoMedia(true);  // ERR,no_media на час спроби не шлеться
  select((SrcId)lastSaved_);
  autostartTick();
}

void SourceManager::autostartEnd() {
  asPending_ = false;
  Events::quietNoMedia(false);
}

// Викликається з loop(): sd/usb у scan — чекаємо; idle — тихо назад у off; інакше автостарт завершено.
void SourceManager::autostartTick() {
  if (!asPending_) return;
  switch (Autostart::progress(cur_, state())) {
    case Autostart::Progress::Wait: return;
    case Autostart::Progress::Done: autostartEnd(); return;
    case Autostart::Progress::Revert:
      LOGI(TAG, "автостарт: %s не відкрито, повертаємось у src=off", srcName(cur_));
      select(SrcId::Off);  // STATE,off,idle; ERR немає (no_media приглушено до autostartEnd)
      autostartEnd();
      return;
  }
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
    {
      APP_WHERE("src:deactivate");
      prev->deactivate();  // завершується до activate() нового (BT: AVRCP pause, прийом PCM вимкнено)
    }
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
    nx->setScope(scope_);
    LOGI(TAG, "activate %s", srcName(id));
    HeapPhase::mark(actPhase(id));
    {
      APP_WHERE("src:activate");
      r = nx->activate();
    }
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
    const bool before = DeviceState::usb();  // M11f: до оновлення (потрібне політиці автовідкриття)
    DeviceState::setUsb(f);
    Events::media(DeviceState::sd(), f);
    LOGI(TAG, "MEDIA usb → %d (присутність флешки: %s)", f ? 1 : 0, usbPresName(UsbPresence::state()));
    // M11f: src=usb, idle, списку немає, presence 0→1 → той самий шлях, що й повторне SRC,usb (select(), гілка id == cur_).
    // Рішення — чиста політика; тут лише виклик. Одна спроба на подію: presence після невдачі не змінюється → нового фронту немає.
    const PlayState st = state();
    const UsbHotplug::Env e{cur_, st, hub_.id() != 0, before, f, st == PlayState::Scan || wantsFastLoop()};
    const UsbHotplug::Verdict v = UsbHotplug::decide(e);
    if (cur_ == SrcId::USB && f && !before) LOGI(TAG, "автовідкриття USB: %s", UsbHotplug::verdictName(v));
    if (v == UsbHotplug::Verdict::Open) {
      ISource* u = src_[(int)SrcId::USB];
      if (u && u->retryMedia() == Res::Ok) publish(false);  // STATE,usb,scan; далі LISTID/TRACK/… — як після SRC,usb
      else emitErr(Res::NoMedia, nullptr);                  // як у select(): без циклу повторів; STATE,usb,idle уже чинний
    }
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
    APP_WHERE("src:publish_audio");
    if (cur_ != SrcId::Off && st == PlayState::Play) audio_->unmute();
    else audio_->mute();
  }
  pubSrc_ = cur_;
  pubState_ = st;
  pubShuf_ = shuf_;
  pubRep_ = rep_;
  {
    APP_WHERE("src:publish_state");  // перед цим могло бути unmute() (мʼютекс AudioOut) — див. audio_out.cpp
    Events::state(cur_, st, shuf_, rep_);
  }
}

// M11c2a: порядок повного стану (контракт v5): STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID, далі TRACK, FOLDER, META, TIME. Порядок задає
// ListSeq::emitFull (чиста логіка, перевіряється тестом на ПК); тут лише реалізація кроків. LISTID шлеться завжди (id=0 → LISTID,0,0,0,0).
void SourceManager::emitFullState() {
  struct Steps {  // локальний клас має доступ до приватних членів SourceManager
    SourceManager& m;
    void state() { m.publish(true); }
    void media() { Events::media(DeviceState::sd(), DeviceState::usb()); }
    void bt() {
      char name[33];
      DeviceState::btName(name, sizeof name);
      Events::bt(DeviceState::btConnected(), name);
    }
    void scope() { Events::scope(m.scope_); }  // M7b
    void autostart() { Events::autostart(m.autostart_); }
    void listId() { m.emitListId(); }
    void info() {
      ISource* s = m.src_[(int)m.cur_];
      if (s) s->emitInfo();
    }
  } steps{*this};
  ListSeq::emitFull(steps);
}

void SourceManager::emitListId() { Events::listId(hub_.id(), hub_.tracks(), hub_.folders(), hub_.truncated()); }

// M11c2a. Список став чинним (finishScan, також Overflow). LISTID — ПЕРЕД TRACK (його шле emitTrackInfo після цього виклику).
void SourceManager::onListReady(const Playlist& pl, bool truncated) {
  const uint16_t f = PlaylistLists::Folders(pl).count();
  const uint16_t id = hub_.onReady(pl, truncated, f);
  LOGI(TAG, "список: id=%u треків=%u папок(з треками)=%u обрізано=%d", (unsigned)id, (unsigned)pl.tracks(), (unsigned)f, truncated ? 1 : 0);
#if DBG_CMDS
  if (!ListCodec::foldersConsistent(PlaylistLists::Folders(pl), f, pl.tracks()))  // суцільність діапазонів, Σ = треків (тимчасово ≈180 Б стека)
    LOGW(TAG, "список: діапазони папок НЕ суцільні (Σ кількостей ≠ треків)");
#endif
  Events::listId(id, pl.tracks(), f, truncated);
}

// Список власника pl перестав бути чинним: один раз LISTID,0,0,0,0, лише якщо попередній id ≠ 0 (ListHub::onLost).
void SourceManager::onListLost(const Playlist& pl) {
  if (!hub_.onLost(&pl)) return;
  LOGI(TAG, "список втрачено: LISTID,0");
  Events::listId(0, 0, 0, false);
}

// M11c2a. LIST/FLIST: усе в задачі app; кадр будується на її стеку (≈275 Б буфер + збирач) і ставиться в lo-чергу ОДИН раз
// (Link::send: одна спроба; за повної черги чекає ≤ kTxWaitMs, потім витісняє найстаріший і рахує втрату). Носій не читається.
// c.u1()/c.u2() — аргументи, розібрані роутером (M11c1: перший/кількість; ≥1, кількість ≤ 32).
void SourceManager::handleList(const Cmd& c) {
  char buf[ListPage::kBuf];
  const bool fl = c.id == proto::CmdId::FList;
#if DBG_CMDS
  const uint32_t t0 = micros();
#endif
  const ListHub::Result r = hub_.serve(fl ? ListCodec::Op::FList : ListCodec::Op::List, cur_, state(), c.u1(), c.u2(), buf);
#if DBG_CMDS
  const uint32_t dt = micros() - t0;  // без Link::send (він може чекати місця в черзі)
#endif
  if (r.err) {
    Events::err(r.err, proto::cmdName(c.id));
    return;
  }
  Link::send(buf, r.frameLen, Link::Pri::Lo);
#if DBG_CMDS
  if (fl) ldiag_.flist++;
  else ldiag_.list++;
  if (dt > ldiag_.maxUs) ldiag_.maxUs = dt;
#endif
}

// M11c2b. PLAYFILE,<n>[,<id>]: порядок перевірок нормативний (синтаксис — роутер) → стан → stale_list → діапазон n. Помилка нічого не змінює.
// Виконання — ISource::playFile (sd/usb: nav_.jump + playTrack, як NEXT/FNEXT; bt/off до цього місця не доходять: gate → bad_state).
// Окремої відповіді немає: результат S3 бачить за TRACK/FOLDER/META/TIME/STATE. Нових даних у RAM немає.
void SourceManager::handlePlayFile(const Cmd& c) {
  const ListCodec::Ctx x{cur_, state(), hub_.id(), hub_.tracks(), hub_.folders()};
  const char* err = ListPage::errOf(ListPage::checkPlayFile(x, c.u1(), c.hasArg2 != 0, c.u2()));
  if (err) {
    Events::err(err, proto::cmdName(c.id));
    return;
  }
  ISource* s = src_[(int)cur_];
  if (!s) {  // недосяжно: gate пропускає лише sd/usb; захист
    emitErr(Res::BadState, proto::cmdName(c.id));
    return;
  }
  const Res r = s->playFile(c.u1());
  if (r != Res::Ok) emitErr(r, proto::cmdName(c.id));
  publish(false);  // STATE після TRACK/FOLDER/META/TIME, які породив старт треку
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
      autostartEnd();  // M7b: вибір джерела користувачем скасовує спробу автостарту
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
    case CmdId::Scope: {  // M7b: будь-який state і src=off; відлуння лише при зміні, далі джерело саме шле TRACK
      const bool v = c.arg != 0;
      const bool changed = v != scope_;
      scope_ = v;
      if (changed) {
        persist();
        Events::scope(v);  // відлуння — перед TRACK, який породить setScope активного sd/usb
      }
      for (int i = 1; i <= 3; i++) src_[i]->setScope(v);
      return;
    }
    case CmdId::Autostart: {  // M7b: будь-який state; лише зберігається й віддзеркалюється
      const bool v = c.arg != 0;
      if (v != autostart_) {
        autostart_ = v;
        persist();
        Events::autostart(v);
      }
      return;
    }
    case CmdId::BtPair: {  // M7a: лише при src=bt; результат — подія BT,pairing,, підтверджень немає
      Res r = cur_ == SrcId::BT ? g_bt.pair() : Res::BadState;
      if (r != Res::Ok) emitErr(r, proto::cmdName(c.id));  // ERR,bad_state,BTPAIR (src≠bt або вже підключено)
      return;
    }
    case CmdId::BtForget:  // M7a: у будь-якому стані; результат — подія BT,disconnected,
      g_bt.forget();
      return;
    case CmdId::List:      // M11c2a: аргументи розібрані роутером; відповідь — рівно один кадр LIST/FLIST або ERR (handleList)
    case CmdId::FList:
      handleList(c);
      return;
    case CmdId::PlayFile:  // M11c2b: синтаксис розібрав роутер; далі стан → stale_list → діапазон (handlePlayFile)
      handlePlayFile(c);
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
#if DBG_CMDS
  static const char* const kIdleWhere[4] = {"src:off.idle", "src:bt.idle", "src:sd.idle", "src:usb.idle"};  // M9b/C: де стоїть app (лише діагностика)
#endif
  for (int i = 1; i <= 3; i++) {  // фонові події неактивних джерел (BT: звʼязок, реконект)
    if ((SrcId)i != cur_ && src_[i]) {
      APP_WHERE(kIdleWhere[i]);
      src_[i]->idleLoop(nowMs);
    }
  }
  ISource* s = src_[(int)cur_];
  if (s) {
    APP_WHERE("src:active.loop");
    s->loop(nowMs);
  }
  if (audio_) audio_->retryUnmute();  // M9b: повтор відкладеного unmute() (мʼютекс не взято); ≤ kAudioUnmuteRetryMax спроб
#if ENABLE_USB_CH376
  {
    APP_WHERE("src:presence");
    presenceTick(nowMs);
  }
#endif
  publish(false);  // STATE після TRACK/FOLDER/META/TIME, які породив loop()
  autostartTick();  // M7b: завершення спроби автостарту
}




