#include "sources/sd_source.h"

#include <Arduino.h>
#include <esp_system.h>
#include <stdio.h>
#include <string.h>

#if ENABLE_USB_CH376
#include "esp_heap_caps.h"
#include "usb/usb_presence.h"
#endif
#include "audio/pcm_arena.h"
#include "config.h"
#include "core/app.h"
#include "core/device_state.h"
#include "core/events.h"
#include "storage/resume_store.h"
#include "storage/resume_vol.h"
#include "util/app_where.h"
#include "util/diag.h"
#include "util/heap_phases.h"
#include "util/stall_watch.h"
#include "util/log.h"
#include "media/scope.h"
#include "media/sd_probe_policy.h"
#include "util/utf8.h"

namespace {

// Код з контракту. Якщо в proto::errc є відповідна константа — замінити.
constexpr const char* kErrTooMany = "too_many_files";
constexpr int kListPerSlice = 12;
static_assert(kScanPathMax > Resume::kPathMax, "буфер шляху має вміщати шлях резюме + NUL");

#if DBG_CMDS
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#endif

inline bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

constexpr uint16_t kNoTag = 0xFFFF;

uint32_t hwRand() { return esp_random(); }  // генератор для shuffle (у тестах на ПК — детермінований)

// FNV-1a по трьох полях (роздільник 0x1F) — компактний відбиток надісланого META
uint32_t metaHash(const char* a, const char* t, const char* al) {
  uint32_t h = 2166136261u;
  const char* f[3] = {a, t, al};
  for (int k = 0; k < 3; k++) {
    for (const uint8_t* p = (const uint8_t*)f[k]; *p; p++) h = (h ^ *p) * 16777619u;
    h = (h ^ 0x1Fu) * 16777619u;
  }
  return h;
}

const char* scanStName(Scanner::St s) {
  switch (s) {
    case Scanner::St::Running: return "running";
    case Scanner::St::Done: return "done";
    case Scanner::St::Overflow: return "overflow";
    case Scanner::St::Failed: return "failed";
    default: return "idle";
  }
}

}  // namespace

#define TAG SRCPROF_(tag)  // M4b4: тег логу з профілю (SD: "sdsrc", USB: "usbsrc")
#if ENABLE_USB_CH376
#define SRC_IS_USB (prof_.ownsMount)
#else
#define SRC_IS_USB false
#endif

// ============================================================ життєвий цикл

bool SdSource::begin() {
  nav_.init(histBuf_, kHistLen, hwRand);
  dec_.init(g_audio, media_.reader());
  bool ok = media_.begin();
  media_.poll(millis());  // початковий mount; події не шлемо — MEDIA піде з HELLO/GET
  if (!SRC_IS_USB) DeviceState::setSd(media_.mounted());  // M5c4b: usb не зберігаємо; USB-том відкриває activate()
  LOGI(TAG, "begin: %s %s", SRC_IS_USB ? "флешка" : "картка", media_.mounted() ? "є" : "немає");
  return ok;
}

Res SdSource::activate() {
  if (!PcmArena::acquire(PcmArena::Owner::Sd)) return Res::BadState;  // область ще у BT: порядок порушено
#if ENABLE_USB_CH376
  dec_.init(g_audio, media_.reader());  // M4b4: спільний декодер → читач і слот рівня цього джерела (сесії зараз нема)
  dec_.setLevelSlot(prof_.slot);
  dec_.setFillMax(prof_.ownsMount ? (uint32_t)kUsbFillMaxBytes : 0);  // USB: короткі докачування (≈18 мс замість ≈65 мс)
#endif
  if (!dec_.start()) {                                                // задача mp3 (створюється один раз)
    PcmArena::release(PcmArena::Owner::Sd);
    return Res::DecodeFail;
  }
  active_ = true;
  scanRetry_ = 0;
#if ENABLE_USB_CH376
  if (prof_.ownsMount && !media_.mounted()) {  // USB (M4c2): без блокування app
    if (!UsbPresence::mayOpen()) {  // Absent або Unsupported, підтверджене повним відкриттям (M4c3): без відкриття й без очікування 3 с
      st_ = PlayState::Idle;
      LOGI(TAG, "activate: флешки немає (присутність: %s)", usbPresName(UsbPresence::stateForOpen()));
      return Res::NoMedia;
    }
    startOpen();  // Present/Unknown і ще не підтверджене Unsupported: STATE,usb,scan одразу, відкриття — кроками в loop()
    return Res::Ok;
  }
#endif
  if (!SRC_IS_USB && !kSdDetectOn && !media_.mounted()) {  // M8/5: без детектора наявність картки визначає спроба монтування при SRC,sd
    const bool ok = media_.mount();
    if (ok != DeviceState::sd()) {  // результат змінився → MEDIA (STATE піде від менеджера після activate)
      DeviceState::setSd(ok);
      Events::media(DeviceState::sd(), DeviceState::usb());
    }
  }
  if (!media_.mounted()) {
    st_ = PlayState::Idle;
    LOGI(TAG, "activate: носія немає");
    return Res::NoMedia;  // менеджер пошле STATE,sd,idle і ERR,no_media
  }
  startScan();
  return Res::Ok;
}

void SdSource::deactivate() {
  g_audio.mute();  // мʼют ДО зупинки (ідемпотентно: менеджер уже мʼютив) — без клацань і «хвостів»
#if ENABLE_USB_CH376
  const bool wasScan = active_ && st_ == PlayState::Scan;  // M4c1: вимір переривання скану
  const uint32_t tDeact = millis();
#endif
  if (active_ && (st_ == PlayState::Play || st_ == PlayState::Pause)) saveResume(false);  // позиція ДО зупинки сесії; носія нема — не пишеться
  stopJobs();      // скан, DBG-читання, сесія декодера; після цього файл закрито
  g_sources.onListLost(pl_);  // M11c2a: зміна src / src=off|bt → список не чинний (LISTID,0 один раз; для SD без USB арена тут не очищується, але список уже не віддається)
  active_ = false;
  st_ = PlayState::Idle;
#if ENABLE_USB_CH376
  if (prof_.ownsMount) {
    // M4c1: ексклюзивність — усі ресурси USB (том, файл, каталоги, кеш, порт чіпа) вільні ДО activate() наступного джерела.
    media_.unmount();  // ідемпотентно (політика могла вважати том закритим)
    LOGI(TAG, "deactivate: ресурси USB %s%s", UsbVolume::get().held() ? "ЛИШИЛИСЬ ЗАЙНЯТИМИ" : "звільнено",
         wasScan ? " (скан перервано)" : "");
    if (wasScan) LOGI(TAG, "скан USB перервано, ресурси звільнено за %u мс", (unsigned)(millis() - tDeact));
  }
  pl_.clear();      // арена плейлиста спільна для SD і USB: наступне джерело скануватиме її заново
  scanned_ = false;
#endif
  PcmArena::release(PcmArena::Owner::Sd);  // область вільна для BT
}

void SdSource::loop(uint32_t now) {
  StallWatch::disarm();  // M5c6: app повернулась у loop — сторож зависання після скану знято
  {
    APP_WHERE("sd:service");  // hot-plug опитування носія (SPI/USB) + DBG-завдання
    service(now);
  }
  if (!active_) return;
#if ENABLE_USB_CH376
  if (open_ != Open::None) {  // M4c2: відкриття USB по кроках
    openStep(now);
    return;
  }
#endif
  if (sus_ != Sus::None) {  // M5c3: чекаємо Removed; скан/відтворення не рухаємо
    susStep(now);
    return;
  }
  if (st_ == PlayState::Scan) {
    APP_WHERE("sd:scan_step");
    scanStep();
  } else if (st_ == PlayState::Play || st_ == PlayState::Pause) {
    APP_WHERE("sd:poll_player");
    pollPlayer(now);
  }
}

#if ENABLE_USB_CH376
// M4c1: під час скану USB app не чекає чергу команд 10 мс між порціями; черга обслуговується щоітерації (одна порція ≈ kScanSliceMs).
bool SdSource::wantsFastLoop() const {
  return prof_.ownsMount && active_ && st_ == PlayState::Scan && sus_ == Sus::None;
}
#endif

void SdSource::service(uint32_t now) {
  // M8/5: SD без детектора (kSdDetectOn=0) опитуємо лише при src=sd або src=off. Під BT/USB не чіпаємо SPI й не робимо спроб монтування
  // (пік heap BT, USB-обмін); стан картки уточнюється при поверненні в off або SRC,sd. З детектором — як раніше.
  const bool probeAllowed = SRC_IS_USB || SdProbe::mayProbe(kSdDetectOn, active_, g_sources.current() == SrcId::Off);
  if (probeAllowed) {
    MediaEvent ev = media_.poll(now);
    if (ev != MediaEvent::None) onMedia(ev);
  }
  runDbg();
}

// ============================================================ hot-plug

// M5c3. Дубль (відскок, повторна подія, DBG,media,ins): присутність уже така — нічого не зупиняємо й не мʼютимо.
// Прийнята подія: мʼют (якщо SD активне) → зупинка скану/сесії, закриття файлу, скидання плейлиста/кола/історії.
// NVS-резюме тут не пишеться. Помилки читання від зниклої картки не рахуються (див. sus_). BT активне: лише MEDIA.
void SdSource::onMedia(MediaEvent ev) {
  const bool ins = ev == MediaEvent::Inserted;
  if (!SRC_IS_USB && ins == DeviceState::sd()) {  // Inserted при вже змонтованому / Removed при вже відсутньому (USB: UsbMedia дубля не дає)
    if (ins) insDup_++;
    else remDup_++;
    LOGI(TAG, "картка: дубль %s ігноровано (state=%s)", ins ? "Inserted" : "Removed", stateName(st_));
    return;
  }
  if (ins) insOk_++;
  else remOk_++;
  if (active_ && !ins && st_ != PlayState::Idle) g_audio.mute();  // тиша одразу, ще до зупинки сесії (ідемпотентно)
  stopJobs();
  pl_.clear();
  g_sources.onListLost(pl_);  // M11c2a: вставили/вийняли носій → список не чинний (лише якщо це список саме цього обʼєкта: SD і USB мають окремі Playlist)
  scanned_ = false;
  scanRetry_ = 0;
  if (ins && active_ && st_ != PlayState::Idle) {  // страховка: після вставлення стан має бути idle, інакше «play без сесії»
    LOGW(TAG, "вставлення при state=%s: скидання в idle", stateName(st_));
    g_audio.mute();
    st_ = PlayState::Idle;
  }
#if ENABLE_USB_CH376
  if (prof_.ownsMount) {
    UsbPresence::volumeLost();  // M4c2: присутність → Absent; MEDIA піде з onMediaChanged() (тому прапорець оновлюємо тут)
    bool f = false;
    if (UsbPresence::takeChange(f)) DeviceState::setUsb(f);
    media_.unmount();  // том і драйвер закриваємо тут — сесії вже нема
  } else {
    DeviceState::setSd(ins);
  }
#else
  DeviceState::setSd(ins);
#endif
  LOGI(TAG, "%s %s", SRC_IS_USB ? "флешку" : "картку", ins ? "вставлено" : "вийнято");
  g_sources.onMediaChanged();  // MEDIA, refreshMedia() активного джерела, STATE
  Diag::logHeap(SRC_IS_USB ? "usb-media" : "sd-media");
}

Res SdSource::refreshMedia() {
  if (!active_) return Res::Ok;
  if (!media_.mounted()) {
    if (st_ == PlayState::Idle) return Res::Ok;  // помилку вже було
    stopJobs();
    st_ = PlayState::Idle;
    return Res::NoMedia;
  }
  if (st_ == PlayState::Idle) startScan();  // картку вставили при активному SD
  return Res::Ok;
}

// M4c2: повторне SRC,usb для активного джерела без тому (idle). Absent/Unsupported — як раніше лише ERR,no_media; інакше
// відкриття стартує (Ok → менеджер пошле STATE,usb,scan).
// M8/5: SD без детектора: повторне SRC,sd без картки (idle) — нова спроба монтування; вдалась → MEDIA,1 і скан (Ok), ні → ERR,no_media.
Res SdSource::retryMedia() {
#if ENABLE_USB_CH376
  if (prof_.ownsMount) {
    if (!active_) return Res::NoMedia;
    if (st_ != PlayState::Idle) return Res::Ok;  // скан, відкриття або відтворення вже йдуть
    if (!UsbPresence::mayOpen()) return Res::NoMedia;
    scanRetry_ = 0;
    startOpen();
    return Res::Ok;
  }
#endif
  if (kSdDetectOn || !active_ || st_ != PlayState::Idle || media_.mounted()) return Res::NoMedia;
  const bool ok = media_.mount();
  if (ok != DeviceState::sd()) {
    DeviceState::setSd(ok);
    Events::media(DeviceState::sd(), DeviceState::usb());
  }
  if (!ok) return Res::NoMedia;
  scanRetry_ = 0;
  startScan();
  return Res::Ok;
}

#if ENABLE_USB_CH376
void SdSource::startOpen() {
  st_ = PlayState::Scan;
  scanRetry_ = 0;
  open_ = Open::WaitHeap;
  openT0_ = millis();
  openFree0_ = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
  openSteps_ = openMaxMs_ = 0;
  LOGI(TAG, "відкриття USB розпочато (кроками), free %u Б", (unsigned)openFree0_);
}

// Один короткий крок відкриття. Очікування вільного heap після BT (≥ kUsbPreActivateFreeHeap, до kUsbPreActivateWaitMs) — теж
// без блокування: STATE,usb,scan уже віддано, команди обробляються.
void SdSource::openStep(uint32_t now) {
  if (open_ == Open::WaitHeap) {
    const uint32_t fr = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
    const uint32_t el = (uint32_t)(now - openT0_);
    // M4c3: після SRC,bt реконект може завершитись уже після перемикання (пік ≈10–14 КБ збігався з відкриттям USB → min_free 4,8 КБ):
    // чекаємо, поки BT-лінк заспокоїться (не довше kUsbBtSettleMaxMs), а потім — звільнення heap як раніше.
    const bool btBusy = !g_bt.linkQuiet(now, kUsbBtQuietMs);  // M9b/B: не лише busy, а й тиша ≥ kUsbBtQuietMs після останньої події BT
    if ((fr < kUsbPreActivateFreeHeap && el < kUsbPreActivateWaitMs) || (btBusy && el < kUsbBtSettleMaxMs)) return;
    LOGI(TAG, "відкриття: чекав heap/BT %u мс (free %u → %u Б, BT зайнятий=%d)", (unsigned)el, (unsigned)openFree0_, (unsigned)fr, btBusy ? 1 : 0);
    if (!media_.mountBegin()) {
      open_ = Open::None;
      st_ = PlayState::Idle;
      g_sources.publishNow();  // STATE,usb,idle раніше за ERR
      Events::err(proto::errc::kNoMedia);
      return;
    }
    open_ = Open::Mounting;
    openT0_ = now;
    return;
  }
  const uint32_t t0 = millis();
  const IMedia::MountPoll r = media_.mountStep(now);
  const uint32_t dt = millis() - t0;
  openSteps_++;
  if (dt > openMaxMs_) openMaxMs_ = dt;
  if (dt > kUsbOpenStepWarnMs) LOGW(TAG, "крок відкриття %u мс (> %u мс)", (unsigned)dt, (unsigned)kUsbOpenStepWarnMs);
  if (r == IMedia::MountPoll::Pending) return;
  open_ = Open::None;
  LOGI(TAG, "відкриття USB завершено за %u мс: кроків %u, найдовший %u мс", (unsigned)(now - openT0_), (unsigned)openSteps_, (unsigned)openMaxMs_);
  if (r == IMedia::MountPoll::Done) {
    startScan();
    return;
  }
  st_ = PlayState::Idle;
  LOGI(TAG, "відкриття: носія немає");
  g_sources.publishNow();  // STATE,usb,idle раніше за ERR,no_media
  Events::err(proto::errc::kNoMedia);
}

void SdSource::abortOpen() {
  if (open_ == Open::None) return;
  const uint32_t t0 = millis();
  const uint32_t f0 = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
  if (open_ == Open::Mounting) media_.mountAbort();
  open_ = Open::None;
  LOGI(TAG, "відкриття USB перервано, ресурси звільнено за %u мс; heap free %u → %u Б", (unsigned)(millis() - t0), (unsigned)f0,
       (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
}
#endif

void SdSource::stopJobs() {
#if ENABLE_USB_CH376
  abortOpen();  // M4c2: відкриття USB переривається першим (звільняє порт чіпа)
#endif
  const bool wasScan = scanner_.state() == Scanner::St::Running;
  scanner_.abort();  // закриває каталоги, звільняє пул імен підкаталогів
#if ENABLE_USB_CH376
  media_.scanEnd();  // M4c1: кеш секторів звільнено (і при перериванні скану); ідемпотентно
#endif
  if (wasScan) HeapPhase::mark(HeapPhase::ScanEnd);
  endSession();  // зупиняє декодер і закриває файл (це ж закриває й DBG,sdread)
  rdOpen_ = false;
  job_ = Dbg::None;
  sus_ = Sus::None;    // M5c3: відкладений вердикт збою втрачає сенс
  errRun_ = 0;
  tagTrack_ = kNoTag;  // плейлист міг змінитись
  nav_.detach();       // коло й історія недійсні разом із плейлистом
}

void SdSource::endSession() {
  if (dec_.sessionActive()) {
    g_audio.mute();  // тиша до зупинки продюсера
    dec_.stopSession();
  }
  // M5c2/H2: подію кінця, що не дійшла до pollPlayer, забираємо тут; продюсера вже нема → DAC не лишаємо розмʼюченим
  if (dec_.takeEvent() != Mp3Player::Ev::None && !g_audio.isMuted()) g_audio.mute();
  takeTags(false);  // розбір міг завершитись між опитуваннями; cur_ ще відповідає сесії
  if (media_.reader().isOpen()) media_.reader().close();
}

SourceStatus SdSource::status() const {
  bool pl = st_ == PlayState::Play || st_ == PlayState::Pause;
  return SourceStatus{st_, pl ? dec_.posMs() / 1000 : 0, pl ? dec_.durMs() / 1000 : 0};
}

// ============================================================ скан

void SdSource::startScan() {
  st_ = PlayState::Scan;
  g_sources.onListLost(pl_);  // M11c2a: арена зараз буде перезаписана — попередній список не чинний (LISTID,0, якщо він був)
  scanned_ = true;
  cur_ = 0;
  tagTrack_ = kNoTag;
  nav_.detach();  // перестановка живе в арені, яку скан перезаписує
  errRun_ = 0;
#if ENABLE_USB_CH376
  if (SRC_IS_USB) media_.scanBegin();  // M4c1: кеш секторів (heap) — лише на час скану
#endif
  if (SRC_IS_USB) media_.scanProfile(0);  // M4b4: профіль скану (лише USB)
  scanner_.start(media_, pl_);
  hpAt_ = millis() + kHeapSamplePeriodMs;
  HeapPhase::mark(HeapPhase::ScanStart);
  LOGI(TAG, "скан розпочато");
}

void SdSource::scanStep() {
  Scanner::St r = scanner_.step(kScanSliceMs);
  if (r == Scanner::St::Running) {
#if ENABLE_USB_CH376
    if (prof_.ownsMount) UsbVolume::get().scanTune();  // M4c1: кожну порцію: віддати кеш при просіданні heap, розширити — коли звільнився
#endif
    const uint32_t now = millis();
    if (due(now, hpAt_)) {  // M4c1: пік використання heap під час скану
      HeapPhase::mark(HeapPhase::ScanPeak);
      hpAt_ = now + kHeapSamplePeriodMs;
    }
    return;
  }
  if (SRC_IS_USB) media_.scanProfile(1);
#if ENABLE_USB_CH376
  media_.scanEnd();  // M4c1: кеш секторів звільнено до finishScan (знімок профілю вже взято)
#endif
  HeapPhase::mark(HeapPhase::ScanEnd);
  finishScan(r);
}

static void stallThunk(void* p) { static_cast<SdSource*>(p)->stallDump(); }

void SdSource::finishScan(Scanner::St r) {
  StallWatch::arm(&stallThunk, this, kStallWatchMs);  // M5c6: не повернулись у loop за kStallWatchMs → один дамп стану
  endGuard_.reset();
  const ScanStats& s = scanner_.stats();
  LOGI(TAG, "скан %s: %u мс (робота %u мс), треків=%u папок=%u (з треками %u), арена=%u/%u", scanStName(r),
       (unsigned)s.wallMs, (unsigned)s.busyMs, (unsigned)s.tracks, (unsigned)s.foldersTotal,
       (unsigned)s.foldersWithTracks, (unsigned)pl_.used(), (unsigned)Playlist::capacity());
  Diag::logHeap(SRC_IS_USB ? "usb-scan" : "sd-scan");
#if ENABLE_USB_CH376
  if (prof_.ownsMount)  // M4c1: найдовший крок = верхня межа затримки реакції на SRC/STOP (разом із очікуванням черги)
    LOGI(TAG, "скан: найдовший крок %u мс", (unsigned)s.advMaxMs);
  if (prof_.ownsMount && s.wallMs > kUsbScanWarnMs)
    LOGW(TAG, "скан %u мс > %u мс: надто довгий (варіанти — у звіті M4b4)", (unsigned)s.wallMs, (unsigned)kUsbScanWarnMs);
#endif
  if (r == Scanner::St::Failed) {
    if (scanRetry_ == 0) {  // M5c3: перший збій міг бути від виймання картки — чекаємо Removed (st_ лишається scan)
      sus_ = Sus::Scan;
      susAt_ = millis();
      media_.recheck();  // M8/5: без детектора — негайна проба присутності (картку могли вийняти); Removed надійде до кінця очікування
      LOGI(TAG, "скан: збій, вердикт відкладено на %u мс (картка?)", (unsigned)kCardLossGraceMs);
      return;
    }
    scanFailed();
    return;
  }
  if (pl_.tracks() == 0) {
    g_sources.onListLost(pl_);  // M11c2a: порожній носій — списку немає (id уже 0 після startScan: події не буде)
    st_ = PlayState::Idle;
#if ENABLE_USB_CH376
    if (prof_.ownsMount) media_.unmount();  // порожня флешка: том закрито (прапорець MEDIA веде UsbPresence)
#endif
    Events::err(proto::errc::kNoMedia, "empty");  // носій є, але mp3 немає
    return;
  }
#if ENABLE_USB_CH376
#endif
  nav_.attach(pl_.permBuf(), pl_.tracks());  // перестановка — у зарезервованому хвості арени
  g_sources.onListReady(pl_, r == Scanner::St::Overflow);  // M11c2a: LISTID,<id>,… ПЕРЕД TRACK (його шле emitTrackInfo нижче); обрізано = Overflow
  // M5b1: збережений трек із позиції; запису/файлу нема → перший трек за каталогом із нуля. У shuffle він перший у колі.
  uint32_t off = 0, ms = 0;
  uint16_t rt = loadResume(off, ms);
  if (rt == Playlist::kNone) {
    rt = 0;
    off = ms = 0;
  }
  cur_ = rt;
  fitScope();  // M7b: SCOPE=1 → набір = папка збереженого треку (резюме від SCOPE не залежить)
  if (nav_.on()) nav_.startAt(cur_);
  st_ = PlayState::Stop;
  emitTrackInfo((int32_t)(ms / 1000));  // TRACK, FOLDER, META, TIME (збережена позиція); далі STATE,sd,play від менеджера
  if (r == Scanner::St::Overflow) Events::err(kErrTooMany);
  errRun_ = 0;
  Pick p = nav_.play(cur_);             // як PLAY зі stop: історія й коло shuffle ведуться звично
  playTrack(p.to, p.why, p.act, off, ms);
  Diag::logHeap("resume");
}

// Збій скану (після відкладеного вердикту або повторний): повтор або idle + ERR.
void SdSource::scanFailed() {
  if (media_.mounted() && scanRetry_ < kSdScanRetries) {  // частоту могло бути знижено — пробуємо ще
    scanRetry_++;
    LOGW(TAG, "помилка скану, повтор %u/%u", (unsigned)scanRetry_, (unsigned)kSdScanRetries);
    startScan();
    return;
  }
  g_sources.onListLost(pl_);  // M11c2a: збій скану — списку немає (id уже 0 після startScan: події не буде)
  st_ = PlayState::Idle;  // якщо носій зник — Removed повідомить hot-plug
  const bool mounted = media_.mounted();
#if ENABLE_USB_CH376
  if (prof_.ownsMount) media_.unmount();  // остаточний збій скану: том закрито
#endif
  if (mounted) Events::err(proto::errc::kReadFail, "scan");
}

// Кінець очікування Removed (M5c3): картка на місці → збій справжній, обробка як раніше.
void SdSource::susStep(uint32_t now) {
  if (!due(now, susAt_ + kCardLossGraceMs)) return;
  const Sus s = sus_;
  sus_ = Sus::None;
  LOGI(TAG, "Removed не надійшов за %u мс — збій %s справжній", (unsigned)kCardLossGraceMs, s == Sus::Scan ? "скану" : "читання");
  if (s == Sus::Scan) scanFailed();
  else onPlayError(Res::ReadFail);
}

// ============================================================ події треку (M3c)

void SdSource::sendTime() {
  SourceStatus s = status();  // у stop/idle → 0, 0
  Events::position(s.posS, s.durS);
}

void SdSource::emitFolder() {
  int f = pl_.folderOf(cur_);
  char nm[kEvFolderNameMax + 1] = {0};
  if (f >= 0) {
    char full[kMediaNameMax];
    if (pl_.folderName(f, full, sizeof full)) Utf8::copySafe(nm, sizeof nm, full);
  }
  Events::folder(nm, f >= 0 ? pl_.folderTracks(f) : 0);
}

// Найкраще відоме: теги, якщо вони розібрані саме для cur_; порожня назва → імʼя файлу без .mp3.
void SdSource::buildMeta(char* a, char* t, char* al) {
  a[0] = t[0] = al[0] = 0;
  if (tagTrack_ == cur_) {
    const Id3::Tags& g = dec_.tags();
    memcpy(a, g.artist, kEvMetaFieldMax + 1);
    memcpy(t, g.title, kEvMetaFieldMax + 1);
    memcpy(al, g.album, kEvMetaFieldMax + 1);
    a[kEvMetaFieldMax] = t[kEvMetaFieldMax] = al[kEvMetaFieldMax] = 0;
  }
  if (!t[0]) {
    char full[kMediaNameMax];
    if (pl_.trackName(cur_, full, sizeof full)) Utf8::copySafe(t, kEvMetaFieldMax + 1, full);
  }
}

// META одразу з відомим (при зміні треку — імʼя файлу; GET/HELLO — уже розібрані теги)
void SdSource::emitMeta() {
  char a[kEvMetaFieldMax + 1], t[kEvMetaFieldMax + 1], al[kEvMetaFieldMax + 1];
  buildMeta(a, t, al);
  shownHash_ = metaHash(a, t, al);
  Events::meta(a, t, al);
}

void SdSource::pushMeta() {
  char a[kEvMetaFieldMax + 1], t[kEvMetaFieldMax + 1], al[kEvMetaFieldMax + 1];
  buildMeta(a, t, al);
  uint32_t h = metaHash(a, t, al);
  if (h == shownHash_) return;  // нічого нового
  shownHash_ = h;
  Events::meta(a, t, al);
}

// Результат розбору тегів сесії (задача mp3 підняла tagSeq): привʼязуємо до cur_ і, якщо треба, шлемо повторний META.
void SdSource::takeTags(bool emit) {
  uint32_t seq = dec_.tagSeq();
  if (seq == tagSeqSeen_) return;
  tagSeqSeen_ = seq;
  tagTrack_ = cur_;
  LOGI(TAG, "теги #%u: v1=%d v2=%u за %u мкс", (unsigned)cur_ + 1, (dec_.tagMask() & Id3::kFoundV1) ? 1 : 0,
       (unsigned)dec_.tagVer(), (unsigned)dec_.tagUs());
  if (emit) pushMeta();
}

// M7b: набір навігації за SCOPE. Діапазон лише міняється в ShufNav (пул shuffle перебудовується, історія лишається).
bool SdSource::fitScope() {
  if (!pl_.tracks()) return false;
  const Scope::Range r = Scope::range(pl_, scope_, cur_);
  if (r.lo == nav_.rangeLo() && r.cnt == nav_.rangeCnt()) return false;
  nav_.setRange(r.lo, r.cnt);
  return true;
}

// M7b: SCOPE=0 → номер у всьому списку; SCOPE=1 → номер у папці й кількість треків папки.
void SdSource::emitTrackNo() {
  uint16_t n = (uint16_t)(cur_ + 1), total = pl_.tracks();
  Scope::trackPos(pl_, scope_, cur_, n, total);
  Events::track(n, total);
}

// Порядок за контрактом: TRACK, FOLDER, META, TIME (STATE додасть менеджер, якщо стан змінився)
void SdSource::emitTrackInfo(int32_t timeS) {
  emitTrackNo();
  emitFolder();
  emitMeta();
  if (timeS > 0) Events::position((uint32_t)timeS, 0);  // відновлення: тривалість зʼявиться з першим кадром
  else sendTime();
}

void SdSource::emitInfo() {
  if (!active_ || !pl_.tracks()) return;
  if (st_ == PlayState::Stop || st_ == PlayState::Play || st_ == PlayState::Pause) {
    takeTags(false);  // віддаємо вже розібрані теги
    emitTrackInfo();
  }
}

// Нова поточна позиція без запуску. Зміна треку → події; той самий трек → лише TIME (позиція скинута).
void SdSource::setCur(uint16_t n) {
  bool changed = n != cur_;
  cur_ = n;
  if (changed) emitTrackInfo();
  else sendTime();
}

// ============================================================ навігація й відтворення (M3b/M3c)

// Загальна передумова команд відтворення/навігації: scan → bad_state; idle → no_media (нема носія або mp3), інакше bad_state.
Res SdSource::ready() const {
  if (st_ == PlayState::Scan) return Res::BadState;
  if (st_ == PlayState::Idle) return (!media_.mounted() || !pl_.tracks()) ? Res::NoMedia : Res::BadState;
  return Res::Ok;
}


void SdSource::note(char why, uint16_t to) {
  hist_[histHead_] = Hist{cur_, to, why};
  histHead_ = (uint8_t)((histHead_ + 1) % kNavHist);
  if (histCnt_ < kNavHist) histCnt_++;
  LOGI(TAG, "перехід '%c': #%u -> #%u", why, (unsigned)cur_ + 1, (unsigned)to + 1);
}

// SHUF: звук не переривається. Увімкнення — поточний трек стає першим у колі й вважається зіграним;
// до завершення скану лише запамʼятовується (старт підбере finishScan). Вимкнення — далі порядок каталогу від поточного.
void SdSource::setShuffle(bool on) {
  if (!nav_.setOn(on)) return;
  LOGI(TAG, "shuffle %s", on ? "увімкнено" : "вимкнено");
  if (on && active_ && (st_ == PlayState::Stop || st_ == PlayState::Play || st_ == PlayState::Pause)) nav_.startAt(cur_);
}

// SCOPE: поточний трек не переривається. Зміна на активному носії: набір і пул shuffle перебудовуються, одразу шлеться
// TRACK (після відлуння SCOPE від менеджера). У scan/idle лише запамʼятовується — набір підбере finishScan.
void SdSource::setScope(bool folderOnly) {
  if (folderOnly == scope_) return;
  scope_ = folderOnly;
  LOGI(TAG, "scope %s", folderOnly ? "папка" : "увесь носій");
  if (!active_ || !pl_.tracks()) return;
  if (st_ != PlayState::Stop && st_ != PlayState::Play && st_ != PlayState::Pause) return;
  if (fitScope() && nav_.on()) nav_.startAt(cur_);
  emitTrackNo();
}

// NEXT/PREV/FNEXT/FPREV: циклічно; з stop/pause одразу починають відтворення. Ручна команда скидає лічильник помилок.
Res SdSource::nav(Nav k) {
  Res r = ready();
  if (r != Res::Ok) return r;
  Pick p{cur_, HAct::Push, 'N', false};
  switch (k) {
    case Nav::Next:
      p = nav_.next(cur_);  // без shuffle — каталог; у shuffle — вперед по історії або наступний у колі
      break;
    case Nav::Prev: {
      bool restart = (st_ == PlayState::Play || st_ == PlayState::Pause) && dec_.posMs() > kPrevRestartMs;
      p = nav_.prev(cur_, restart);  // перезапуск / каталог / (shuffle) історія; файл відкривається знову, скан не повторюється
      break;
    }
    case Nav::FNext:
    case Nav::FPrev: {
      uint16_t to;  // папки — суцільні діапазони (Scope::folderJump); циклічно
      if (!Scope::folderJump(pl_, cur_, k == Nav::FNext, to)) return Res::BadState;
      const char why = (k == Nav::FNext) ? 'F' : 'B';
      p = nav_.jump(to, why);  // у shuffle: незіграний міняється з елементом на вказівнику; в обох випадках — в історію
      break;
    }
  }
  errRun_ = 0;
  endGuard_.reset();
  return playTrack(p.to, p.why, p.act);
}


// M11c2b. PLAYFILE: старт треку n (1..треків, глобальний) з stop/pause/play, як FNEXT/DBG,play. Шлях: nav_.jump → playTrack → startTrack:
//   n = cur_ → перезапуск з 0 без TRACK/FOLDER/META; інший трек → TRACK, FOLDER, META, TIME; SCOPE=1 і інша папка → fitScope (набір = папка треку n);
//   SHUF=1 → jump позначає n зіграним (якщо в наборі), commit(Push) → історія PREV; REP не чіпається; rsmWrite — один запис резюме (шлях n, позиція 0).
// Помилка відкриття/декодування — як у v4 (ERR, автопропуск, kPlayErrStop підряд → stop). Нових NVS-ключів немає.
Res SdSource::playFile(uint16_t n) {
  Res r = ready();  // scan → BadState; idle → NoMedia/BadState (менеджер це вже відсіяв; тут захист)
  if (r != Res::Ok) return r;
  if (n < 1 || n > pl_.tracks()) return Res::BadArg;
  errRun_ = 0;       // ручна команда скидає лічильник помилок (як nav)
  endGuard_.reset();
  Pick p = nav_.jump((uint16_t)(n - 1), 'p');
  return playTrack(p.to, p.why, p.act);
}

// Відкриває файл і запускає сесію. Викликається з app. Нова позиція → події треку (до відкриття файлу).
// ReadFail = файл не відкрито (рішення про пропуск приймає playTrack).
Res SdSource::startTrack(uint16_t n, uint32_t off, uint32_t ms) {
  if (!active_ || !media_.mounted()) return Res::NoMedia;
  if (n >= pl_.tracks()) return Res::BadArg;
  char path[kScanPathMax + kMediaNameMax + 8];
  if (!pl_.trackPath(n, path, sizeof path)) return Res::BadArg;
  if (rdOpen_) {  // DBG,sdread не має ділити читач із відтворенням
    media_.reader().close();
    rdOpen_ = false;
    if (job_ == Dbg::Read) job_ = Dbg::None;
  }
  endSession();  // Play→Play: мʼют, зупинка, закриття; з Stop/Pause/Eof/помилки — просто закриття
  sus_ = Sus::None;  // M5c3: новий старт скасовує відкладений вердикт
  // Обхід M3c (M5c1). Після M5c2 збій сесії мʼютить DAC сам (onPlayError/endSession); прапорець лишено страховкою, дефолт 1.
  // 1 = сесія завжди стартує з замʼючено DAC (задача mp3 чекає розмʼюту), як у перевірених сценаріях; 0 = діагностична збірка.
  if (kAlwaysMuteOnTrackStart) g_audio.mute();  // ідемпотентно
  st_ = PlayState::Stop;  // status() = 0/0, доки сесія не стартувала (відкриття може не вдатись)
  if (n != cur_) {
    cur_ = n;
    if (fitScope() && nav_.on()) nav_.startAt(cur_);  // M7b: інша папка → новий набір, пул без переривання (до TRACK: номер у папці)
    emitTrackInfo();  // TRACK, FOLDER, META, TIME; STATE додасть менеджер
  }
  if (!media_.reader().open(path)) {
    LOGW(TAG, "play: не відкрито #%u", (unsigned)n + 1);
    return media_.mounted() ? Res::ReadFail : Res::NoMedia;
  }
  LOGI(TAG, "play #%u %s (%u Б)", (unsigned)n + 1, path, (unsigned)media_.reader().size());
  if (off) {  // M5c6: резюме у хвості треку (< kResumeTailMs) або за кінцем файлу → з початку (інакше трек закінчується миттєво)
    const PlayGuard::ResumeFix fx = PlayGuard::fixResume(off, ms, media_.reader().size(), kResumeTailMs, kResumeTailGuard);
    if (fx.reset) {
      LOGI(TAG, "резюме: зсув %u Б (%u мс) у хвості треку або за кінцем (розмір %u Б) -> з початку", (unsigned)off, (unsigned)ms,
           (unsigned)media_.reader().size());
      off = ms = 0;
    }
  }
  rsmFrozen_ = false;
#if SKIP_TEST_CMDS
  if (failN_) {  // M5c1: штучний збій — задача mp3 поверне помилку після розмʼюту, далі звичайний шлях (pollPlayer → onPlayError)
    failN_--;
    LOGW(TAG, "failnext: штучний %s для #%u (лишилось %u)", failMode_ ? "decode_fail" : "read_fail", (unsigned)n + 1,
         (unsigned)failN_);
    dec_.injectNext(failMode_ ? Mp3Player::Ev::DecodeFail : Mp3Player::Ev::ReadFail);
  }
#endif
  dec_.startSessionAt(off, ms);
  endGuard_.start(millis());
  st_ = PlayState::Play;
  HeapPhase::mark(HeapPhase::Play);
  hpAt_ = millis() + 5 * kHeapSamplePeriodMs;
  nextTimeAt_ = millis() + kTimeEventMs;
  rsmAt_ = millis() + kResumeSaveMs;
  infoSeq_ = dec_.infoSeq();
  rsmWrite(off, ms);  // новий трек → (cur_, 0); при kAlwaysMuteOnTrackStart=1 DAC ще замʼючено, тож зупинка кешу при записі у флеш не чутна
  // state==play ⇒ DAC має звучати. Менеджер розмʼючує при зміні STATE, але для Play→Play STATE не міняється.
  g_audio.unmute();
  return Res::Ok;
}

// Запуск треку з автопропуском: файл не відкрито → ERR,read_fail і наступний трек; kPlayErrStop підряд → stop.
Res SdSource::playTrack(uint16_t n, char why, HAct act, uint32_t off, uint32_t ms) {
  for (;;) {
    note(why, n);
    Res r = startTrack(n, off, ms);
    if (r == Res::Ok) {
      nav_.commit(act, n);  // історія й курсор міняються лише після успішного запуску
      return r;
    }
    if (r != Res::ReadFail) return r;  // NoMedia / BadArg — нагору
    if (!countFail(r)) return Res::Ok;  // ліміт: state=stop, ERR уже надіслано
    Pick p = nav_.skip(n);              // shuffle: наступний із кола; інакше наступний за каталогом
    n = p.to;
    why = p.why;
    act = p.act;
    off = ms = 0;  // відновлення стосується лише збереженого треку
  }
}

// ERR + лічильник підряд-помилок. false = ліміт досягнуто → stop (STATE надішле менеджер).
bool SdSource::countFail(Res r) {
  Events::err(resCode(r), "play");
  errRun_++;
  if (errRun_ < kPlayErrStop) return true;
  LOGW(TAG, "%u помилок підряд -> stop на #%u", (unsigned)errRun_, (unsigned)cur_ + 1);
  st_ = PlayState::Stop;
  return false;
}

// Помилка під час гри (сесія вже завершена, state=stop): мʼют DAC, ERR і перехід до наступного за списком (REP не враховується).
void SdSource::onPlayError(Res r) {
  if (!g_audio.isMuted()) g_audio.mute();  // M5c2/H2: продюсера нема — рівно один мʼют; вже замʼючений — без дій
  if (!countFail(r)) return;
  Pick p = nav_.skip(cur_);
  playTrack(p.to, p.why, p.act);
}

// Природний кінець треку (state вже stop, файл закрито): REP 0/1/2.
void SdSource::onTrackEnd() {
  if (!pl_.tracks()) return;
  Pick p = nav_.end(cur_, rep_);  // REP 0/1/2; у shuffle — після історії вперед, далі коло
  if (p.stop) {                   // каталог: кінець списку, поточний = перший; shuffle: коло завершено, лишається останній (лише TIME)
    note(p.why, p.to);
    st_ = PlayState::Stop;
    setCur(p.to);
    rsmWrite(0, 0);  // природний стоп: поточний трек із зсувом 0
    return;
  }
  playTrack(p.to, p.why, p.act);
}

Res SdSource::play() {
  Res r = ready();
  if (r != Res::Ok) return r;
  if (st_ == PlayState::Play) return Res::Ok;
  if (st_ == PlayState::Pause) {  // позиція збережена: файл відкрито, задача чекає
    dec_.resume();                // розмʼют DAC зробить менеджер після повернення (задача його дочекається)
    st_ = PlayState::Play;
    nextTimeAt_ = millis() + kTimeEventMs;
    return Res::Ok;
  }
  errRun_ = 0;
  endGuard_.reset();
  Pick p = nav_.play(cur_);       // після завершеного кола shuffle — нове коло (перший ≠ останньому)
  return playTrack(p.to, p.why, p.act);
}

Res SdSource::pause() {
  if (st_ == PlayState::Pause) return Res::Ok;
  if (st_ != PlayState::Play) return Res::BadState;
  g_audio.mute();  // спершу тиша, потім зупинка продюсера
  bool ok = dec_.pause();
  st_ = PlayState::Pause;
  if (ok) {
    sendTime();         // один раз при паузі (якщо сесія вже скінчилась — подію кінця обробить pollPlayer)
    saveResume(false);  // пауза: зсув стабільний, DAC замʼючено
  }
  return Res::Ok;
}

Res SdSource::stop() {
  if (st_ == PlayState::Scan) return Res::BadState;
  errRun_ = 0;
  endGuard_.reset();
  sus_ = Sus::None;  // M5c3: STOP скасовує відкладений вердикт (інакше після очікування стартував би наступний трек)
  if (st_ == PlayState::Play || st_ == PlayState::Pause) {
    endSession();
    st_ = PlayState::Stop;
    pushMeta();  // теги, розібрані до зупинки, але ще не надіслані
    rsmWrite(0, 0);  // stop скидає позицію: той самий трек, зсув 0
  }
  return Res::Ok;
}

// Події задачі mp3 (кінець треку/помилка) і TIME раз на kTimeEventMs.
void SdSource::pollPlayer(uint32_t now) {
  takeTags(true);  // теги нового треку → повторний META (лише якщо змінився)
  if (st_ == PlayState::Play && errRun_ && dec_.posMs() >= kPlayOkMs) errRun_ = 0;  // новий трек відіграв ≥ 1 с
  const bool act = dec_.sessionActive();  // M5c3: ДО takeEvent (finish() ставить ev_ раніше за st_=Idle, тож «нема сесії й нема події» — справжня аномалія)
  Mp3Player::Ev ev = dec_.takeEvent();
  if (ev != Mp3Player::Ev::None) {
    if (media_.reader().isOpen()) media_.reader().close();
    st_ = PlayState::Stop;  // якщо далі не стартує інший трек, менеджер замʼютить DAC і надішле STATE
    switch (ev) {
      case Mp3Player::Ev::Eof:
        LOGI(TAG, "кінець треку #%u", (unsigned)cur_ + 1);
        if (endGuard_.onEnd(now, kShortEndMs, kShortEndRun)) {  // M5c6: трек закінчується миттєво кілька разів підряд → не повторюємо
          LOGW(TAG, "зациклення: %u поспіль завершень швидше за %u мс -> stop", (unsigned)kShortEndRun, (unsigned)kShortEndMs);
          endGuard_.reset();
          g_audio.mute();
          rsmWrite(0, 0);
          Events::err(resCode(Res::DecodeFail), "loop");  // STATE,<src>,stop надішле менеджер (st_ вже stop)
          break;
        }
        onTrackEnd();
        break;
      case Mp3Player::Ev::ReadFail:  // M5c3: може бути наслідком виймання картки — вердикт відкладено (susStep)
        LOGW(TAG, "помилка читання під час відтворення #%u: вердикт відкладено на %u мс (картка?)", (unsigned)cur_ + 1,
             (unsigned)kCardLossGraceMs);
        if (!g_audio.isMuted()) g_audio.mute();  // продюсера нема — тиша одразу
        sus_ = Sus::Play;
        susAt_ = now;
        media_.recheck();  // M8/5: без детектора — негайна проба присутності: вийнято → Removed (MEDIA,0), на місці → звичайний read_fail після очікування
        break;
      default:
        LOGW(TAG, "помилка декодування #%u", (unsigned)cur_ + 1);
        onPlayError(Res::DecodeFail);
        break;
    }
    return;
  }
  if (st_ != PlayState::Play) return;
  if (due(now, hpAt_)) {  // M4c1: мінімум heap у відтворенні (≈ раз на секунду)
    HeapPhase::mark(HeapPhase::Play);
    hpAt_ = now + 5 * kHeapSamplePeriodMs;
  }
  if (!act) {  // M5c3: сторожа — state=play без сесії («зомбі»: звуку нема, команди «ніби працюють»)
    guardN_++;
    LOGW(TAG, "сторожа: state=play без сесії (#%u) -> stop, мʼют", (unsigned)guardN_);
    g_audio.mute();
    endSession();
    st_ = PlayState::Stop;
    return;
  }
  uint32_t seq = dec_.infoSeq();
  if (seq != infoSeq_ || due(now, nextTimeAt_)) {  // одразу, коли зʼявилась тривалість, далі раз на секунду
    infoSeq_ = seq;
    nextTimeAt_ = now + kTimeEventMs;
    sendTime();
  }
  if (due(now, rsmAt_)) {  // раз на kResumeSaveMs під час play
    rsmAt_ = now + kResumeSaveMs;
    saveResume(true);
  }
}

// ============================================================ резюме (M5b1)

// Збережений трек активного SD: індекс у плейлисті або kNone (запису немає/битий/файлу нема → викликач бере перший трек).
uint16_t SdSource::loadResume(uint32_t& off, uint32_t& ms) {
  off = ms = 0;
  Resume::Record rec;
  Resume::ParseErr why = Resume::ParseErr::Ok;
  ResumeStore::Load lr = ResumeStore::load(SRCPROF_(rsm), rec, &why);
  if (lr != ResumeStore::Load::Ok) {
    LOGI(TAG, "резюме: %s -> перший трек", lr == ResumeStore::Load::None ? "запису немає" : "запис пошкоджено");
    return Playlist::kNone;
  }
  const char* path = rec.path;
#if ENABLE_USB_CH376
  if (prof_.volId) {  // M4b4: резюме USB діє лише для тієї самої флешки (серійний номер тому)
    uint32_t st = 0;
    const ResumeVol::Verdict v = ResumeVol::check(rec.path, media_.volumeId(), path, &st);
    if (v != ResumeVol::Verdict::Match) {
      LOGI(TAG, "резюме: %s (збережено %08X, зараз %08X) -> перший трек",
           v == ResumeVol::Verdict::OtherVolume ? "інша флешка" : v == ResumeVol::Verdict::NoId ? "серійний номер невідомий" : "формат запису не той",
           (unsigned)st, (unsigned)media_.volumeId());
      return Playlist::kNone;
    }
  }
#endif
  uint16_t idx = pl_.indexOfPath(path);
  if (idx == Playlist::kNone) {
    LOGI(TAG, "резюме: '%s' немає в плейлисті -> перший трек", path);
    return Playlist::kNone;
  }
  off = rec.off;
  ms = rec.ms;
  LOGI(TAG, "резюме: #%u %s, зсув %u Б, %u мс", (unsigned)idx + 1, path, (unsigned)off, (unsigned)ms);
  return idx;
}

// Запис (cur_, off, ms). Шлях, що не влізає в 255 Б, не зберігається; старий запис стираємо, щоб не вести на інший трек.
bool SdSource::rsmWrite(uint32_t off, uint32_t ms) {
  if (!media_.mounted() || cur_ >= pl_.tracks()) return false;
  char path[Resume::kPathMax + 1];  // стек app, 256 Б
  char* tp = path;                  // куди класти шлях треку (USB: після префікса серійного номера)
  size_t cap = sizeof path;
#if ENABLE_USB_CH376
  if (prof_.volId) {
    const uint32_t id = media_.volumeId();
    if (!id) {  // без серійного номера не можна ні відновити, ні відрізнити флешку
      if (rsmWarn_ != 0xFFFE) {
        rsmWarn_ = 0xFFFE;
        LOGW(TAG, "резюме: серійний номер тому невідомий — не зберігається");
      }
      return false;
    }
    ResumeVol::putPrefix(path, id);
    tp = path + ResumeVol::kPrefix;
    cap = sizeof path - ResumeVol::kPrefix;
  }
#endif
  if (!pl_.trackPath(cur_, tp, cap)) {
    if (rsmWarn_ != cur_) {
      rsmWarn_ = cur_;
      LOGW(TAG, "резюме: шлях треку #%u задовгий — не зберігається", (unsigned)cur_ + 1);
    }
    ResumeStore::erase(SRCPROF_(rsm));
    return false;
  }
  rsmLastOff_ = off;
  return ResumeStore::save(SRCPROF_(rsm), path, off, ms);  // M4c3: замок USB бере NvsStore (NvsGate), не джерело
}

// Поточна позиція декодера → NVS. periodic: лише якщо зсув змінився щонайменше на один кадр відносно останнього запису.
void SdSource::saveResume(bool periodic) {
  if (rsmFrozen_) return;  // M5c6: DBG,resume,tail — не затирати налагоджувальне резюме
  uint32_t off = 0, ms = 0;
  if (!dec_.position(off, ms)) return;
  if (periodic) {
    uint32_t d = off > rsmLastOff_ ? off - rsmLastOff_ : rsmLastOff_ - off;
    if (d < kResumeMinStepBytes) return;
  }
  rsmWrite(off, ms);
}

// ============================================================ DBG
// M8: увесь блок (≈400 рядків; DBG,list|sdread|play|tag|decode|nav|shuf|resume|failnext…) і дамп сторожа потрібні лише консолі UART0 → у релізі
// (DBG_CMDS=0) замінені порожніми заглушками: Flash менший, runDbg() у loop нічого не перевіряє.
#if DBG_CMDS

bool SdSource::dbg(Dbg k, int arg) {
  bool ok = false;
  portENTER_CRITICAL(&s_mux);
  if (pend_ == Dbg::None && job_ == Dbg::None) {
    pend_ = k;
    pendArg_ = arg;
    ok = true;
  }
  portEXIT_CRITICAL(&s_mux);
  return ok;
}

void SdSource::runDbg() {
  if (job_ == Dbg::None) {
    Dbg k;
    int a;
    portENTER_CRITICAL(&s_mux);
    k = pend_;
    a = pendArg_;
    pend_ = Dbg::None;
    portEXIT_CRITICAL(&s_mux);
    if (k == Dbg::None) return;
    job_ = k;
    arg_ = a;
    listPos_ = 0;
    listEnd_ = 0;
    rdOpen_ = false;
  }
  switch (job_) {
    case Dbg::Info: dbgInfo(); job_ = Dbg::None; break;
    case Dbg::Scan: dbgScan(); job_ = Dbg::None; break;
    case Dbg::List: dbgList(); break;
    case Dbg::Read: dbgRead(); break;
    case Dbg::Play: dbgPlay(); job_ = Dbg::None; break;
    case Dbg::Decode: dbgDecode(); job_ = Dbg::None; break;
    case Dbg::Nav: dbgNav(); job_ = Dbg::None; break;
    case Dbg::Tag: dbgTag(); job_ = Dbg::None; break;
    case Dbg::Shuf: dbgShuf(); job_ = Dbg::None; break;
    case Dbg::ShufTest: dbgShufTest(); job_ = Dbg::None; break;
    case Dbg::Resume: dbgResume(false); job_ = Dbg::None; break;
    case Dbg::ResumeClear: dbgResume(true); job_ = Dbg::None; break;
    case Dbg::ResumeTail: dbgResumeTail(); job_ = Dbg::None; break;
    case Dbg::FailNext: dbgFailNext(); job_ = Dbg::None; break;
    default: job_ = Dbg::None; break;
  }
}

void SdSource::dbgInfo() {
  MediaInfo mi;
  media_.info(mi);
  if (mi.cdPin >= 0) LOGI(TAG, "sd: присутність=%d змонтовано=%d CD GPIO%d raw=%d", mi.present, mi.mounted, mi.cdPin, mi.cdRaw);
  else LOGI(TAG, "sd: присутність=%d змонтовано=%d (опитування %u мс)", mi.present, mi.mounted, (unsigned)kSdProbeIntervalMs);
  LOGI(TAG, "sd: SPI=%u МГц тип=%s FS=%s обсяг=%u МБ помилок підряд=%u всього=%u", (unsigned)mi.mhz, mi.cardType, mi.fs,
       (unsigned)mi.sizeMb, (unsigned)mi.errStreak, (unsigned)mi.errTotal);
  LOGI(TAG, "sd: джерело active=%d state=%s плейлист=%u треків, арена %u/%u Б", active_, stateName(st_),
       (unsigned)pl_.tracks(), (unsigned)pl_.used(), (unsigned)Playlist::capacity());
}

void SdSource::dbgScan() {
  if (!scanned_) { LOGI(TAG, "скану ще не було (SRC,%s)", srcName(SRCPROF_(id))); return; }
  const ScanStats& s = scanner_.stats();
  LOGI(TAG, "scan[%s]: %u мс (робота %u мс) треків=%u папок=%u (з треками %u) записів=%u", scanStName(scanner_.state()),
       (unsigned)s.wallMs, (unsigned)s.busyMs, (unsigned)s.tracks, (unsigned)s.foldersTotal, (unsigned)s.foldersWithTracks,
       (unsigned)s.entries);
  LOGI(TAG, "scan: відкинуто: приховані=%u довгі=%u глибоко=%u каталоги_err=%u не_влізло=%u%s", (unsigned)s.hidden,
       (unsigned)s.longName, (unsigned)s.deepDirs, (unsigned)s.dirErr, (unsigned)s.dropped,
       s.overflow ? " (ПЕРЕПОВНЕННЯ, скан зупинено)" : "");
  if (SRC_IS_USB) media_.scanProfile(2, s.wallMs, s.busyMs);  // M4b4
}

void SdSource::dbgList() {
  if (scanner_.state() == Scanner::St::Running) { LOGW(TAG, "list: триває скан"); job_ = Dbg::None; return; }
  uint16_t total = pl_.tracks();
  if (listPos_ == 0 && listEnd_ == 0) {  // ініціалізація
    listEnd_ = (arg_ <= 0 || arg_ > total) ? total : (uint16_t)arg_;
    LOGI(TAG, "list: треків=%u папок=%u арена=%u/%u, показано %u", (unsigned)total, (unsigned)pl_.folders(),
         (unsigned)pl_.used(), (unsigned)Playlist::capacity(), (unsigned)listEnd_);
    if (!listEnd_) { job_ = Dbg::None; return; }
  }
  char path[kScanPathMax];
  char name[kMediaNameMax];
  for (int k = 0; k < kListPerSlice && listPos_ < listEnd_; k++, listPos_++) {
    int f = pl_.folderOf(listPos_);
    if (f < 0 || !pl_.folderPath(f, path, sizeof path) || !pl_.trackName(listPos_, name, sizeof name)) {
      LOGW(TAG, "list: %u — помилка запису", (unsigned)listPos_ + 1);
      continue;
    }
    LOGI(TAG, "%4u [%s] %s", (unsigned)listPos_ + 1, path, name);
  }
  if (listPos_ >= listEnd_) job_ = Dbg::None;
}

void SdSource::dbgRead() {
  IFileReader& rd = media_.reader();
  if (!rdOpen_) {
    if (scanner_.state() == Scanner::St::Running) { LOGW(TAG, "sdread: триває скан"); job_ = Dbg::None; return; }
    if (!media_.mounted()) { LOGW(TAG, "sdread: носія немає"); job_ = Dbg::None; return; }
    if (!active_ || st_ != PlayState::Stop) {  // буфер читання — вхідний буфер PcmArena, власник Sd
      LOGW(TAG, "sdread: потрібен src=%s у стані stop (сесії немає)", srcName(SRCPROF_(id)));
      job_ = Dbg::None;
      return;
    }
    if (arg_ < 1 || arg_ > (int)pl_.tracks()) {
      LOGW(TAG, "sdread: номер 1..%u (спершу SRC,%s для скану)", (unsigned)pl_.tracks(), srcName(SRCPROF_(id)));
      job_ = Dbg::None;
      return;
    }
    char path[kScanPathMax + kMediaNameMax + 8];
    if (!pl_.trackPath((uint16_t)(arg_ - 1), path, sizeof path) || !rd.open(path)) {
      LOGW(TAG, "sdread: не відкрито #%d", arg_);
      job_ = Dbg::None;
      return;
    }
    LOGI(TAG, "sdread #%d %s (%u Б)", arg_, path, (unsigned)rd.size());
    rdOpen_ = true;
    rdBytes_ = 0;
    rdBusyUs_ = 0;
    rdT0_ = millis();
  }
  size_t cap = 0;
  uint8_t* buf = dec_.scratch(cap);
  uint32_t t = millis();
  do {
    uint32_t a = micros();
    size_t n = rd.read(buf, cap);
    rdBusyUs_ += micros() - a;
    if (n == 0) {
      uint32_t wall = millis() - rdT0_;
      uint32_t kbs = rdBusyUs_ ? (uint32_t)((uint64_t)rdBytes_ * 1000000ULL / 1024 / rdBusyUs_) : 0;
      uint32_t kbsWall = wall ? (uint32_t)((uint64_t)rdBytes_ * 1000ULL / 1024 / wall) : 0;
      LOGI(TAG, "sdread: %u Б%s, у читанні %u мс → %u КБ/с; з паузами порцій %u мс → %u КБ/с", (unsigned)rdBytes_,
           rd.failed() ? " (ПОМИЛКА)" : "", (unsigned)(rdBusyUs_ / 1000), (unsigned)kbs, (unsigned)wall, (unsigned)kbsWall);
      rd.close();
      rdOpen_ = false;
      job_ = Dbg::None;
      return;
    }
    rdBytes_ += n;
  } while ((uint32_t)(millis() - t) < kReadSliceMs);
}


// DBG,play,<n>: відтворити трек n із DBG,list (з будь-якого стану SD, окрім скану/idle).
void SdSource::dbgPlay() {
  if (!active_ || st_ == PlayState::Scan || st_ == PlayState::Idle) {
    LOGW(TAG, "play: потрібен src=%s зі скануванням, що завершилось (state=%s)", srcName(SRCPROF_(id)), stateName(st_));
    return;
  }
  if (arg_ < 1 || arg_ > (int)pl_.tracks()) {
    LOGW(TAG, "play: номер 1..%u", (unsigned)pl_.tracks());
    return;
  }
  errRun_ = 0;
  Pick p = nav_.jump((uint16_t)(arg_ - 1), 'd');
  Res r = playTrack(p.to, p.why, p.act);
  if (r != Res::Ok) Events::err(resCode(r), "dbgplay");
}

// DBG,failnext,<n>[,read|decode]: наступні n стартів треку штучно завершуються помилкою (M5c1; лише з SKIP_TEST_CMDS=1).
void SdSource::dbgFailNext() {
#if SKIP_TEST_CMDS
  failN_ = (uint8_t)(arg_ & 0xFF);
  failMode_ = (arg_ & 0x100) ? 1 : 0;
  LOGI(TAG, "failnext: наступні %u стартів -> %s (помилок підряд зараз %u з %u)", (unsigned)failN_,
       failMode_ ? "decode_fail" : "read_fail", (unsigned)errRun_, (unsigned)kPlayErrStop);
#else
  LOGW(TAG, "failnext: вимкнено (SKIP_TEST_CMDS=0)");
#endif
}

// DBG,nav: стан навігації та історія переходів (лише лог).
void SdSource::dbgNav() {
  uint16_t total = pl_.tracks();
  LOGI(TAG, "nav: state=%s rep=%u shuf=%d scope=%d набір=[%u+%u) помилок підряд=%u (ліміт %u)", stateName(st_), (unsigned)rep_,
       nav_.on() ? 1 : 0, scope_ ? 1 : 0, (unsigned)nav_.rangeLo(), (unsigned)nav_.rangeCnt(), (unsigned)errRun_,
       (unsigned)kPlayErrStop);
  if (!total) {
    LOGI(TAG, "nav: плейлист порожній");
  } else {
    int f = pl_.folderOf(cur_);
    unsigned first = pl_.folderFirst(f), cnt = pl_.folderTracks(f);
    LOGI(TAG, "nav: поточний #%u/%u, папка %d діапазон %u..%u (%u тр.)", (unsigned)cur_ + 1, (unsigned)total, f, first + 1,
         first + cnt, cnt);
  }
  char buf[kNavHist * 14 + 8];
  size_t w = 0;
  buf[0] = 0;
  for (uint8_t k = 0; k < histCnt_; k++) {  // від найстарішого до найновішого
    const Hist& h = hist_[(histHead_ + kNavHist - histCnt_ + k) % kNavHist];
    int n = snprintf(buf + w, sizeof buf - w, " %c%u>%u", h.why, (unsigned)h.from + 1, (unsigned)h.to + 1);
    if (n < 0 || (size_t)n >= sizeof buf - w) break;
    w += (size_t)n;
  }
  LOGI(TAG, "nav: історія(%u):%s", (unsigned)histCnt_, histCnt_ ? buf : " порожньо");
  LOGI(TAG, "nav: причини: N next, P prev, R перезапуск, F fnext, B fprev, p play");
  LOGI(TAG, "nav: причини: e кінець->наступний, r repeat-1, z кінець списку, x пропуск помилки, d DBG,play, p PLAYFILE");
  LOGI(TAG, "nav: причини shuffle: S next з кола, H prev по історії, h вперед по історії, P prev за каталогом (історія порожня)");
}

// DBG,tag,<n>: розібрати теги треку n без відтворення (src=sd у stop; скретч — вхідний буфер області PCM).
void SdSource::dbgTag() {
  if (!active_ || st_ != PlayState::Stop || rdOpen_ || dec_.sessionActive()) {
    LOGW(TAG, "tag: потрібен src=%s у стані stop (state=%s)", srcName(SRCPROF_(id)), stateName(st_));
    return;
  }
  if (arg_ < 1 || arg_ > (int)pl_.tracks()) {
    LOGW(TAG, "tag: номер 1..%u", (unsigned)pl_.tracks());
    return;
  }
  char path[kScanPathMax + kMediaNameMax + 8];
  IFileReader& rd = media_.reader();
  if (!pl_.trackPath((uint16_t)(arg_ - 1), path, sizeof path) || !rd.open(path)) {
    LOGW(TAG, "tag: не відкрито #%d", arg_);
    return;
  }
  size_t cap = 0;
  uint8_t* buf = dec_.scratch(cap);
  Id3::Tags t;
  Id3::Info inf;
  uint32_t t0 = micros();
  uint8_t mask = Id3::parse(rd, buf, cap, t, &inf);
  uint32_t us = micros() - t0;
  bool failed = rd.failed();
  rd.close();
  LOGI(TAG, "tag #%d: v2=%u v1=%d, тег %u Б, кадрів %u, прочитано %u Б%s%s, розбір %u мкс", arg_, (unsigned)inf.ver,
       (mask & Id3::kFoundV1) ? 1 : 0, (unsigned)inf.tagBytes, (unsigned)inf.frames, (unsigned)inf.readBytes,
       inf.cut ? " (УРІЗАНО лімітом)" : "", failed ? " (ПОМИЛКА читання)" : "", (unsigned)us);
  static const char* const kName[3] = {"artist", "title", "album"};
  const char* val[3] = {t.artist, t.title, t.album};
  for (int i = 0; i < 3; i++) {
    const Id3::FieldInfo& f = inf.f[i];
    char hex[kId3DbgRaw * 3 + 1];
    size_t w = 0;
    for (uint8_t k = 0; k < f.rawN; k++) w += (size_t)snprintf(hex + w, sizeof hex - w, "%02X ", (unsigned)f.raw[k]);
    hex[w] = 0;
    LOGI(TAG, "tag: %-6s src=v%u enc=%u raw=[%s] -> '%s'", kName[i], (unsigned)f.src, (unsigned)f.enc, hex, val[i]);
  }
  Diag::logHeap("tag");
}

void SdSource::dbgDecode() {
  Mp3Stats s;
  dec_.stats(s);
  uint32_t posS = dec_.posMs() / 1000, durS = dec_.durMs() / 1000;
  LOGI(TAG, "decode: state=%s сесія=%d поз=%u с трив=%u с%s | %u Гц %u кан %u кбіт/с", stateName(st_),
       (int)dec_.state(), (unsigned)posS, (unsigned)durS, dec_.durEstimated() ? " (оцінка)" : "", (unsigned)s.hz,
       (unsigned)s.ch, (unsigned)s.kbps);
  LOGI(TAG, "decode: кадрів=%u пропущено=%u ресинхр.=%u | underrun=%u overrun=н/д (кільця немає) write_timeout=%u paced=%u",
       (unsigned)s.frames, (unsigned)s.skipped, (unsigned)s.resyncs, (unsigned)s.underruns, (unsigned)s.writeTimeouts,
       (unsigned)s.paced);
  LOGI(TAG, "decode: час кадру сер.=%u макс.=%u мкс; тривалість кадру сер.=%u мкс; навантаження сер.=%u.%u%% макс.=%u.%u%%",
       (unsigned)s.decAvgUs, (unsigned)s.decMaxUs, (unsigned)s.frameAvgUs, (unsigned)(s.loadAvgPm / 10),
       (unsigned)(s.loadAvgPm % 10), (unsigned)(s.loadMaxPm / 10), (unsigned)(s.loadMaxPm % 10));
  uint32_t kbs = s.rdBusyUs ? (uint32_t)((uint64_t)s.rdBytes * 1000000ULL / 1024 / s.rdBusyUs) : 0;
  LOGI(TAG, "decode: вхід %u/%u Б, PCM-кадр %u Б; читання %u КБ, %u КБ/с (у читанні), макс. виклик %u мкс",
       (unsigned)s.inFill, (unsigned)s.inCap, (unsigned)s.pcmBytes, (unsigned)(s.rdBytes / 1024), (unsigned)kbs,
       (unsigned)s.rdMaxUs);
  LOGI(TAG, "decode: область PCM: власник=%s, %u Б", PcmArena::ownerName(PcmArena::owner()), (unsigned)kPcmArenaBytes);
  Diag::logHeap("decode");
}


// DBG,shuf: режим, позиція кола k/N, початок перестановки, хвіст історії, якість esp_random().
void SdSource::dbgShuf() {
  const Shuffle& e = nav_.eng();
  LOGI(TAG, "shuf: режим=%d активний=%d коло завершено=%d | коло k/N=%u/%u відновлень=%u перестановка=%s", nav_.on() ? 1 : 0,
       nav_.active() ? 1 : 0, nav_.ended() ? 1 : 0, (unsigned)e.played(), (unsigned)e.size(), (unsigned)e.rounds(),
       !e.started() ? "—" : e.check() ? "OK" : "ПОШКОДЖЕНА");
  if (e.started()) {
    char buf[kDbgShufHead * 7 + 8];
    size_t w = 0;
    buf[0] = 0;
    for (uint16_t i = 0; i < kDbgShufHead && i < e.size(); i++) {
      int n = snprintf(buf + w, sizeof buf - w, "%s%u", i == e.played() && i ? "|" : "", (unsigned)e.at(i) + 1);
      if (n < 0 || (size_t)n >= sizeof buf - w) break;
      w += (size_t)n;
      if (i + 1 < kDbgShufHead && i + 1 < e.size() && w + 1 < sizeof buf) buf[w++] = ' ', buf[w] = 0;
    }
    LOGI(TAG, "shuf: перестановка[0..%u] (треки з 1; до '|' — зіграні): %s", (unsigned)(kDbgShufHead - 1), buf);
  }
  const TrackHistory& h = nav_.hist();
  char hb[kDbgHistTail * 8 + 8];
  size_t w = 0;
  hb[0] = 0;
  uint16_t from = h.count() > kDbgHistTail ? (uint16_t)(h.count() - kDbgHistTail) : 0;
  for (uint16_t i = from; i < h.count(); i++) {
    int n = snprintf(hb + w, sizeof hb - w, " %s%u", i == h.cursor() ? ">" : "", (unsigned)h.at(i) + 1);
    if (n < 0 || (size_t)n >= sizeof hb - w) break;
    w += (size_t)n;
  }
  LOGI(TAG, "shuf: історія %u/%u курсор=%u (від старих до нових, '>' — курсор):%s", (unsigned)h.count(), (unsigned)h.capacity(),
       (unsigned)h.cursor(), h.count() ? hb : " порожньо");
  // Якість esp_random(): частка одиниць (очікується ≈ 50%) і кількість різних значень у вибірці
  uint32_t ones = 0, distinct = 0;
  uint32_t smp[kRngHealthSamples];  // вибірка на стеку app (256 Б)
  for (uint16_t i = 0; i < kRngHealthSamples; i++) {
    smp[i] = esp_random();
    ones += (uint32_t)__builtin_popcount(smp[i]);
    bool dup = false;
    for (uint16_t j = 0; j < i && !dup; j++) dup = smp[j] == smp[i];
    if (!dup) distinct++;
  }
  const uint32_t bits = (uint32_t)kRngHealthSamples * 32, lo = bits / 2 - bits / 16, hi = bits / 2 + bits / 16;  // ≈ ±6%, ≈5,7σ
  bool ok = ones >= lo && ones <= hi && distinct + 2 >= kRngHealthSamples;
  LOGI(TAG, "shuf: esp_random: одиниць %u/%u (норма %u..%u), різних %u/%u -> %s", (unsigned)ones, (unsigned)bits, (unsigned)lo,
       (unsigned)hi, (unsigned)distinct, (unsigned)kRngHealthSamples, ok ? "OK" : "ПІДОЗРІЛО");
}

// DBG,shuftest: самоперевірка рушія на залізі (окремий буфер, живе коло не чіпається).
// Для кількох N: повні кола — кожен трек рівно раз, межа кола без збігу; у непарних колах — ручний стрибок посередині.
void SdSource::dbgShufTest() {
  uint16_t buf[kShufTestMax];
  uint8_t seen[(kShufTestMax + 7) / 8];
  uint16_t sizes[7] = {1, 2, 3, 7, 32, 100, 0};
  uint16_t real = pl_.tracks() > kShufTestMax ? kShufTestMax : pl_.tracks();
  sizes[6] = real;
  bool all = true;
  Shuffle t;
  for (int si = 0; si < 7; si++) {
    const uint16_t n = sizes[si];
    if (!n || n > kShufTestMax) continue;
    t.attach(buf, n, hwRand);
    bool ok = true;
    uint16_t prev = Shuffle::kNone;
    for (uint16_t c = 0; c < kShufTestCircles && ok; c++) {
      memset(seen, 0, sizeof seen);
      uint16_t cnt = 0;
      bool jumped = false;
      while (cnt < n && ok) {
        if (!jumped && (c & 1) && cnt > 0 && cnt == n / 2) {
          jumped = true;
          uint16_t x = (uint16_t)(esp_random() % n);
          bool was = !(seen[x >> 3] & (1u << (x & 7)));
          bool r = t.jump(x);
          if (r != was) { ok = false; break; }
          if (r) {
            seen[x >> 3] |= (uint8_t)(1u << (x & 7));
            cnt++;
            prev = x;
          }
          continue;
        }
        uint16_t v = t.next(prev);
        if (v >= n || (seen[v >> 3] & (1u << (v & 7)))) { ok = false; break; }
        if (cnt == 0 && c > 0 && n >= 2 && v == prev) { ok = false; break; }  // межа кола
        seen[v >> 3] |= (uint8_t)(1u << (v & 7));
        cnt++;
        prev = v;
      }
      if (ok && (!t.check() || !t.atEnd())) ok = false;
    }
    LOGI(TAG, "shuftest N=%u кіл=%u -> %s", (unsigned)n, (unsigned)kShufTestCircles, ok ? "OK" : "FAIL");
    all = all && ok;
  }
  if (nav_.eng().started() && !nav_.eng().check()) {
    LOGW(TAG, "shuftest: жива перестановка пошкоджена");
    all = false;
  }
  LOGI(TAG, "shuftest: %s", all ? "OK" : "FAIL");
}

// DBG,resume,tail,<мс>: записує резюме поточного треку як «кінець треку мінус N мс» (позиція за тривалістю, зсув пропорційно розміру файлу).
// Потрібен трек у play/pause з відомою тривалістю. Далі періодичний запис і запис при deactivate не затирають його (rsmFrozen_ до нового старту).
void SdSource::dbgResumeTail() {
  const uint32_t n = (uint32_t)arg_;
  const uint32_t dur = dec_.durMs();
  const uint32_t size = media_.reader().isOpen() ? media_.reader().size() : 0;
  if (!active_ || (st_ != PlayState::Play && st_ != PlayState::Pause) || !dur || !size) {
    LOGW(TAG, "resume,tail: потрібен трек у play/pause з відомою тривалістю (стан=%d, тривалість %u мс, розмір %u Б)", (int)st_, (unsigned)dur,
         (unsigned)size);
    return;
  }
  const uint32_t ms = dur > n ? dur - n : 0;
  const uint32_t off = (uint32_t)((uint64_t)size * ms / dur);
  rsmFrozen_ = true;
  const bool ok = rsmWrite(off, ms);
  LOGI(TAG, "resume,tail: #%u зсув=%u Б час=%u мс (кінець − %u мс, тривалість %u мс) %s", (unsigned)cur_ + 1, (unsigned)off, (unsigned)ms, (unsigned)n,
       (unsigned)dur, ok ? "записано" : "НЕ ЗАПИСАНО");
}

// M5c6: стан для сторожа (з esp_timer). Показує, де стоїть задача mp3, мʼют DAC, резюме й лічильники.
void SdSource::stallDump() {
  LOGW(TAG, "сторожа: STATE scan > %u мс після скану, app не повернулась у loop", (unsigned)kStallWatchMs);
  LOGW(TAG, "стан: st=%d active=%d sus=%d cur=#%u rep=%u shuf=%d errRun=%u треків=%u", (int)st_, (int)active_, (int)sus_, (unsigned)cur_ + 1,
       (unsigned)rep_, (int)nav_.on(), (unsigned)errRun_, (unsigned)pl_.tracks());
  uint32_t off = 0, ms = 0;
  const bool pos = dec_.position(off, ms);
  LOGW(TAG, "резюме/позиція: %s зсув=%u Б час=%u мс, тривалість=%u мс, останній запис зсув=%u Б, заморожено=%d", pos ? "є" : "нема", (unsigned)off,
       (unsigned)ms, (unsigned)dec_.durMs(), (unsigned)rsmLastOff_, (int)rsmFrozen_);
  Mp3Player::Snap s;
  dec_.snap(s);
  LOGW(TAG, "mp3: st=%d ev=%d req=%u де=%s %u мс тому, старти=%u eof=%u read=%u dec=%u stop=%u, чекав розмʼюту довго %u разів", (int)s.st, (int)s.ev,
       (unsigned)s.req, Mp3Player::whereName(s.where), (unsigned)s.whereAgoMs, (unsigned)s.starts, (unsigned)s.endEof, (unsigned)s.endRead,
       (unsigned)s.endDec, (unsigned)s.endStop, (unsigned)s.waitLong);
  LOGW(TAG, "аудіо: мʼют=%d, перериває=%d; читач відкрито=%d", (int)g_audio.isMuted(), (int)g_audio.aborting(), (int)media_.reader().isOpen());
  {  // M9b/C: де саме стоїть app і скільки (мітки APP_WHERE; AppWhere::bindCurrentTask() у setup())
    char b[200];
    const AppWhere::Snap w = AppWhere::snapshot(millis());
    AppWhere::format(w, b, sizeof b);
    LOGW(TAG, "%s", b);
    if (w.worstWhere) LOGW(TAG, "app: найдовша завершена мітка %s %u мс", w.worstWhere, (unsigned)w.worstMs);
  }
  Diag::logTasks();  // стеки й назви задач; черга команд у main.cpp не публікується
}

// DBG,resume: що збережено для активного SD, що знайдено в плейлисті. DBG,resume,clear: стерти запис (у play його
// перепише наступний періодичний запис).
void SdSource::dbgResume(bool clear) {
  if (!active_) {
    LOGW(TAG, "resume: потрібен src=%s", srcName(SRCPROF_(id)));
    return;
  }
  if (clear) {
    bool ok = ResumeStore::erase(SRCPROF_(rsm));
    LOGI(TAG, "resume: запис %s стерто%s", ResumeStore::key(SRCPROF_(rsm)), ok ? "" : " (ПОМИЛКА)");
    return;
  }
  Resume::Record rec;
  Resume::ParseErr why = Resume::ParseErr::Ok;
  ResumeStore::Load lr = ResumeStore::load(SRCPROF_(rsm), rec, &why);
  if (lr == ResumeStore::Load::None) {
    LOGI(TAG, "resume: %s — запису немає", ResumeStore::key(SRCPROF_(rsm)));
  } else if (lr == ResumeStore::Load::Bad) {
    LOGI(TAG, "resume: %s — запис є, CRC/формат: ПОМИЛКА (%s)", ResumeStore::key(SRCPROF_(rsm)), Resume::errName(why));
  } else {
    const char* rpath = rec.path;
#if ENABLE_USB_CH376
    if (prof_.volId) {
      uint32_t st = 0;
      const ResumeVol::Verdict v = ResumeVol::check(rec.path, media_.volumeId(), rpath, &st);
      LOGI(TAG, "resume: серійний №%08X, зараз %08X -> %s", (unsigned)st, (unsigned)media_.volumeId(),
           v == ResumeVol::Verdict::Match ? "збіг" : v == ResumeVol::Verdict::OtherVolume ? "ІНША флешка" : v == ResumeVol::Verdict::NoId ? "номер невідомий" : "формат не той");
    }
#endif
    LOGI(TAG, "resume: %s шлях='%s' зсув=%u Б час=%u мс CRC ok версія=%u", ResumeStore::key(SRCPROF_(rsm)), rpath,
         (unsigned)rec.off, (unsigned)rec.ms, (unsigned)rec.version);
    if (st_ == PlayState::Scan) {
      LOGI(TAG, "resume: триває скан, плейлист неповний");
    } else {
      uint16_t idx = pl_.indexOfPath(rpath);
      if (idx == Playlist::kNone) LOGI(TAG, "resume: у плейлисті: немає (старт — перший трек)");
      else LOGI(TAG, "resume: у плейлисті: трек #%u з %u", (unsigned)idx + 1, (unsigned)pl_.tracks());
    }
  }
  uint32_t off = 0, ms = 0;
  if ((st_ == PlayState::Play || st_ == PlayState::Pause) && dec_.position(off, ms))
    LOGI(TAG, "resume: зараз #%u зсув=%u Б час=%u мс, останній запис зсув=%u Б", (unsigned)cur_ + 1, (unsigned)off, (unsigned)ms,
         (unsigned)rsmLastOff_);
}

#else  // !DBG_CMDS: реліз

bool SdSource::dbg(Dbg, int) { return false; }
void SdSource::runDbg() {}
void SdSource::stallDump() {}

#endif  // DBG_CMDS



