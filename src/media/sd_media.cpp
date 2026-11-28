#include "media/sd_media.h"

#include <Arduino.h>
#include <SPI.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "SdFat.h"
#include "config.h"
#include "media/sd_probe_policy.h"
#include "pins.h"
#include "util/log.h"
#if DBG_CMDS
#include "esp_heap_caps.h"
#endif

// Без UTF-8 SdFat спотворює не-ASCII імена: -DUSE_UTF8_LONG_NAMES=1 (platformio.ini).
// Якщо SdFatConfig.h перевизначає макрос без #ifndef — зупиняємо збірку, а не ховаємо проблему.
#if defined(USE_UTF8_LONG_NAMES) && !USE_UTF8_LONG_NAMES
#error "SdFat: потрібен USE_UTF8_LONG_NAMES=1 (див. build_flags або SdFatConfig.h у .pio/libdeps)"
#endif

namespace {

constexpr const char* TAG = "sd";
constexpr int kDirHandles = kScanMaxDepth + 1;

SPIClass s_spi(VSPI);
SdFs s_sd;
FsFile s_dirs[kDirHandles];
FsFile s_file;

bool s_mounted = false, s_present = false;
bool s_blocked = false;      // після відмонтування через помилки: чекати фізичного виймання картки
volatile bool s_lostPending = false;  // подія Removed ще не видана (ставить і задача mp3 через noteError)
uint8_t s_speed = 0;         // індекс у kSdSpiMhz
uint8_t s_errStreak = 0;
uint32_t s_errTotal = 0;
uint32_t s_lastOkAt = 0;
uint32_t s_cdBounce = 0;     // M5c3: зміни card-detect, що зникли раніше за kSdDebounceMs
uint32_t s_simCnt = 0;       // M5c3: події, видані poll() за імітацією
#if SKIP_TEST_CMDS
volatile uint8_t s_sim = 0;  // M5c3: (uint8_t)MediaEvent, що чекає на poll(); 0 = нема
#endif

// card-detect
bool s_cdRaw = false, s_cdStable = false;
uint32_t s_cdSince = 0, s_nextMountAt = 0;
bool s_mountFailLogged = false;
// опитування (детектор вимкнено, M8/5): розклад проб + статистика спроб монтування (вимір часу невдалої спроби без картки)
SdProbe::Sched s_sched;
uint8_t s_pollFails = 0;
bool s_quiet = false;                  // M8/5: під час проби не засмічувати лог WARN про відсутню картку (її відсутність — штатна)
bool s_reasonLogged = false;           // M8/5: причину невдачі проби показуємо один раз (проводка/CS), далі тихо; скидається після вдалого монтування
bool s_warnedSlow = false;
uint32_t s_probeN = 0, s_probeFail = 0;                    // спроб монтування / з них невдалих
uint32_t s_failLastMs = 0, s_failMaxMs = 0, s_failSumMs = 0;  // тривалість невдалих спроб
uint32_t s_rmLastMs = 0, s_rmMaxMs = 0;                       // тривалість проби сектора, що виявила виймання
#if DBG_CMDS
uint32_t s_probeHeapMax = 0;           // найбільше падіння free heap за одну спробу (діагностика)
#endif

// SdFat не потокобезпечний: усі звернення до s_sd/s_file/s_dirs та SPI — під цим рекурсивним мʼютексом.
// Власники: app (скан, mount, poll-probe) і задача mp3 (читання файлу під час відтворення).
SemaphoreHandle_t s_mtx = nullptr;
constexpr TickType_t kLockTicks = pdMS_TO_TICKS(kSdLockWaitMs);
struct Guard {
  bool ok;
  explicit Guard(TickType_t t = kLockTicks) : ok(s_mtx && xSemaphoreTakeRecursive(s_mtx, t) == pdTRUE) {}
  ~Guard() { if (ok) xSemaphoreGiveRecursive(s_mtx); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

inline bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }
inline bool cdActive() { return digitalRead(SD_CD_PIN) == (SD_CD_ACTIVE_LOW ? LOW : HIGH); }

void closeAll() {
  for (auto& d : s_dirs) if (d.isOpen()) d.close();
  if (s_file.isOpen()) s_file.close();
}

bool probe() {  // читання сектора 0: картка відповідає?
  uint8_t buf[512];
  return s_sd.card()->readSector(0, buf);
}

bool beginAt(uint8_t idx) {
  SdSpiConfig cfg(PIN_SD_CS, SHARED_SPI, SD_SCK_MHZ(kSdSpiMhz[idx]), &s_spi);
  if (!s_sd.begin(cfg)) {
    // card()==nullptr → картка не пройшла ініціалізацію (CMD0/ACMD41: живлення/проводка/CS);
    // card()!=nullptr і errorCode=0 → картка жива, але ФС не знайдена (формат/розділ)
    SdCard* c = s_sd.card();
    if (s_quiet) {  // M8/5: проба без детектора — картки може не бути, це не помилка: причину друкуємо лише раз (допомагає знайти проводку/CS)
      if (s_reasonLogged) return false;
      s_reasonLogged = true;
    }
    if (!c) LOGW(TAG, "begin(%u МГц): картка не ініціалізувалась (живлення/проводка/CS)", (unsigned)kSdSpiMhz[idx]);
    else LOGW(TAG, "begin(%u МГц): errorCode=0x%02X errorData=0x%02X%s", (unsigned)kSdSpiMhz[idx], (unsigned)c->errorCode(),
              (unsigned)c->errorData(), c->errorCode() ? "" : " — ФС не знайдена (формат/розділ)");
    return false;
  }
  FsFile root = s_sd.open("/", O_RDONLY);
  if (!root.isOpen()) {
    LOGW(TAG, "begin(%u МГц) ок, але корінь не відкрито", (unsigned)kSdSpiMhz[idx]);
    return false;
  }
  root.close();
  return true;
}

bool mountInternal(bool quick = false) {
  if (s_mounted) return true;
  for (uint8_t i = 0; i < kSdSpiSteps; i++) {  // нова картка: з максимальної частоти, відкат при невдачі
    if (i && quick && !s_sd.card()) break;  // M8/5: картка не відповіла на CMD0 — решта сходинок частоти лише втрачає ≈85 мс кожна
    if (beginAt(i)) {
      s_speed = i;
      s_mounted = true;
      s_reasonLogged = false;
      s_errStreak = 0;
      s_lastOkAt = millis();
      LOGI(TAG, "змонтовано, SPI %u МГц", (unsigned)kSdSpiMhz[i]);
      return true;
    }
  }
  s_speed = 0;
  return false;
}

// M8/5. Швидка перевірка «картка відповідає»: власний CMD0 з коротким очікуванням (≈1 мс при 400 кГц). Виміряно на залізі: SdFat begin() без
// картки блокує задачу ≈2002 мс (тайм-аут ініціалізації; MISO без підтяжки «висить» низько = «зайнято»). Картка є, якщо R1 = 0x01 (idle) за ≤ 8
// байтів; 0xFF (лінія в 1) і 0x00 (лінія в 0) — картки немає. Викликати під Guard, коли SdFat не змонтовано (шина вільна).
bool cardAnswersCmd0() {
  // До 5 спроб (повний begin() SdFat пробував CMD0 до 10 разів): картка, що саме встановлюється чи подає живлення, відповість не з першої.
  // Без картки: 5 × ≈0,6 мс + 4 × 2 мс ≈ 11 мс.
  for (int att = 0; att < 5; att++) {
    s_spi.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    for (int i = 0; i < 10; i++) s_spi.transfer(0xFF);  // ≥ 74 такти при CS = HIGH
    digitalWrite(PIN_SD_CS, LOW);
    s_spi.transfer(0xFF);
    const uint8_t cmd0[6] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
    for (uint8_t b : cmd0) s_spi.transfer(b);
    uint8_t r = 0xFF;
    for (int i = 0; i < 8; i++) {
      r = s_spi.transfer(0xFF);
      if (!(r & 0x80)) break;
    }
    digitalWrite(PIN_SD_CS, HIGH);
    s_spi.transfer(0xFF);
    s_spi.endTransaction();
    if (r == 0x01) return true;
    if (att < 4) delay(2);
  }
  return false;
}

// M8/5. Спроба монтування без детектора (завантаження, SRC,sd, опитування): тихо, лише перша сходинка частоти, якщо картка не
// відповіла, з виміром тривалості. Блокує задачу app на час спроби; після невдалої без картки — оцінка ≈85 мс (10×CMD0 при 250 кГц), див. report_M8.
bool probeMount() {
  const uint32_t t0 = millis();
#if DBG_CMDS
  const uint32_t h0 = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
#endif
  s_quiet = true;
  bool ok = false;
  if (s_mounted) {
    ok = true;
  } else if (!cardAnswersCmd0()) {  // картки немає / не відповідає: повний begin() (≈2 с) не запускаємо
    if (!s_reasonLogged) {
      s_reasonLogged = true;
      LOGW(TAG, "картка не відповідає на CMD0 (картки немає або проводка/живлення/CS; MISO без підтяжки)");
    }
  } else {
    ok = mountInternal(true);
  }
  s_quiet = false;
  const uint32_t dt = (uint32_t)(millis() - t0);
  s_probeN++;
  if (!ok) {
    s_probeFail++;
    s_failLastMs = dt;
    s_failSumMs += dt;
    if (dt > s_failMaxMs) s_failMaxMs = dt;
    if (dt > kSdProbeWarnMs && !s_warnedSlow) {
      s_warnedSlow = true;
      LOGW(TAG, "невдала спроба монтування %u мс > %u мс: блокує app (опитування кожні %u мс)", (unsigned)dt, (unsigned)kSdProbeWarnMs,
           (unsigned)kSdProbeIntervalMs);
    }
  }
#if DBG_CMDS
  const uint32_t h1 = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
  if (h0 > h1 && h0 - h1 > s_probeHeapMax) s_probeHeapMax = h0 - h1;
#endif
  return ok;
}

// Проба змонтованої картки: читання сектора 0; при збої — одне повторне (вийнята картка не відповість двічі, шумова похибка — рідко).
// Довга відмова першого читання (> 50 мс) означає «картки немає» — друге читання лише подвоїло б блокування app.
bool probeConfirmed() {
  const uint32_t t0 = millis();
  if (probe()) return true;
  if ((uint32_t)(millis() - t0) <= 50 && probe()) return true;
  const uint32_t dt = (uint32_t)(millis() - t0);
  s_rmLastMs = dt;  // разово при виніманні ≈300 мс (SdFat чекає «зайнято»); далі картка вважається відсутньою й опитується швидкою перевіркою CMD0
  if (dt > s_rmMaxMs) s_rmMaxMs = dt;
  return false;
}

void unmountInternal(bool lost) {
  closeAll();  // усі хендли недійсні; читання одразу повертають помилку
  s_mounted = false;
  s_speed = 0;
  if (lost) { s_lostPending = true; s_blocked = true; }
}

void stepDown() {
  closeAll();
  if (s_speed + 1 < kSdSpiSteps && beginAt(s_speed + 1)) {
    s_speed++;
    LOGW(TAG, "відкат частоти SPI до %u МГц", (unsigned)kSdSpiMhz[s_speed]);
    return;
  }
  LOGW(TAG, "відкат неможливий — відмонтування");
  unmountInternal(true);
}

void noteError(const char* what) {
  s_errTotal++;
  s_errStreak++;
  LOGW(TAG, "помилка (%s), підряд %u/%u", what, (unsigned)s_errStreak, (unsigned)kSdErrUnmount);
  if (s_errStreak >= kSdErrUnmount) {
    LOGW(TAG, "%u помилок підряд — відмонтування", (unsigned)kSdErrUnmount);
    unmountInternal(true);
  } else if (s_errStreak % kSdErrStepDown == 0) {
    stepDown();
  }
}

void okOp() {
  s_errStreak = 0;
  s_lastOkAt = millis();
}

#if SKIP_TEST_CMDS
// Імітація hot-plug (M5c3) із тією ж зміною стану, що й справжня подія. Removed — справжнє відмонтування (далі poll() сам
// змонтує картку знову, якщо вона фізично є); Inserted при змонтованій картці — дубль без дій. None = повторити на наступному poll().
MediaEvent simEvent() {
  Guard g;
  if (!g.ok) return MediaEvent::None;  // SPI зайнятий читанням файлу
  const MediaEvent ev = (MediaEvent)s_sim;
  if (ev == MediaEvent::Removed) {
    if (s_mounted) unmountInternal(false);
    s_present = false;
  } else {
    if (!s_mounted && !mountInternal()) {
      s_sim = 0;
      LOGW(TAG, "імітація ins: mount не вдався (картки немає?)");
      return MediaEvent::None;
    }
    s_present = true;
  }
  s_sim = 0;
  s_simCnt++;
  return ev;
}
#endif

}  // namespace

// ============================================================ SdMedia

bool SdMedia::begin() {
  if (!s_mtx) s_mtx = xSemaphoreCreateRecursiveMutex();
  if (!s_mtx) { LOGE(TAG, "не вдалося створити мʼютекс SdFat"); return false; }
  s_spi.begin(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  if constexpr (kSdDetectOn) {  // M8/5: без детектора пін не чіпаємо (на залізі він «залипає» на «картка є»)
    pinMode(SD_CD_PIN, INPUT_PULLUP);
    s_cdRaw = s_cdStable = cdActive();  // стартовий стан без антидребезгу
  }
  return true;
}

bool SdMedia::mounted() const { return s_mounted; }
bool SdMedia::present() const { return s_present; }

bool SdMedia::mount() {
  Guard g;
  if (!g.ok) return false;
  if constexpr (kSdDetectOn) return mountInternal();
  if (s_mounted) return true;
  const bool ok = probeMount();  // M8/5: явне монтування (SRC,sd без детектора) — це і є визначення наявності картки
  s_present = ok;
  if (ok) s_blocked = false;     // користувач сам просить спробувати цю картку
  return ok;
}

void SdMedia::recheck() {
  if constexpr (!kSdDetectOn) s_sched.request();  // збій читання під час відтворення: перевірити присутність негайно
}

void SdMedia::unmount() {
  Guard g;
  if (g.ok) unmountInternal(false);
}

// Під час відтворення poll() не торкається SPI: з CD-піном присутність — по GPIO; без нього probe()
// виконується лише коли немає активності (читання файлу оновлює s_lastOkAt) і під мʼютексом.
MediaEvent SdMedia::poll(uint32_t now) {
  if (s_lostPending) {  // відмонтування через помилки
    s_lostPending = false;
    s_present = false;
    return MediaEvent::Removed;
  }
#if SKIP_TEST_CMDS
  if (s_sim) return simEvent();
#endif
  if constexpr (kSdDetectOn) {
    bool raw = cdActive();
    if (raw != s_cdRaw) {
      if (s_cdRaw != s_cdStable && raw == s_cdStable) s_cdBounce++;  // зміна не дожила до kSdDebounceMs
      s_cdRaw = raw;
      s_cdSince = now;
    }
    if (raw != s_cdStable && (uint32_t)(now - s_cdSince) >= kSdDebounceMs) {
      s_cdStable = raw;
      if (!raw) { s_blocked = false; s_mountFailLogged = false; }
    }
    if (!s_cdStable) {
      s_present = false;
      if (s_mounted) {
        Guard g;  // читання mp3 уже завершується помилкою (≤ ~300 мс), мʼютекс звільниться
        if (!g.ok) return MediaEvent::None;  // повторимо на наступному poll
        if (s_mounted) { unmountInternal(false); return MediaEvent::Removed; }
      }
      return MediaEvent::None;
    }
    s_present = true;
    if (s_mounted || s_blocked || !due(now, s_nextMountAt)) return MediaEvent::None;
    Guard g;
    if (!g.ok) return MediaEvent::None;
    if (mountInternal()) return MediaEvent::Inserted;
    s_nextMountAt = now + kSdRemountMs;
    if (!s_mountFailLogged) { s_mountFailLogged = true; LOGW(TAG, "картка є (CD), але mount не вдався; повтор кожні %u мс", (unsigned)kSdRemountMs); }
    return MediaEvent::None;
  } else {
    // M8/5: детектора немає — наявність картки визначає проба. За розкладом (kSdProbeIntervalMs) або позачергово (recheck()).
    if (!s_sched.due(now)) return MediaEvent::None;
    const bool urgent = s_sched.urgent;
    s_sched.done(now, s_blocked ? 4 * kSdProbeIntervalMs : kSdProbeIntervalMs);
    if (s_mounted && SdProbe::skipForActivity(now, s_lastOkAt, kSdProbeActiveMs, urgent)) { s_pollFails = 0; return MediaEvent::None; }  // є активність
    Guard g;
    if (!g.ok) {  // SPI зайнятий читанням файлу: картка явно жива; позачергову пробу повторимо
      if (urgent) s_sched.request();
      return MediaEvent::None;
    }
    if (s_mounted) {
      if (probeConfirmed()) { okOp(); s_pollFails = 0; return MediaEvent::None; }
      if (++s_pollFails >= kSdPollFails) {
        s_pollFails = 0;
        unmountInternal(false);
        s_present = false;
        return MediaEvent::Removed;
      }
      return MediaEvent::None;
    }
    if (probeMount()) {
      if (s_blocked) { unmountInternal(false); return MediaEvent::None; }  // та сама збійна картка: мовчки
      s_present = true;
      return MediaEvent::Inserted;
    }
    s_blocked = false;  // не відповідає = картки немає
    s_present = false;
    return MediaEvent::None;
  }
}

void SdMedia::dbgSnap(DbgSnap& o) {
  o.present = s_present;
  o.mounted = s_mounted;
  o.cdStable = s_cdStable;
  o.blocked = s_blocked;
  o.lostPending = s_lostPending;
  o.cdPin = kSdDetectOn ? SD_CD_PIN : -1;
  o.cdLevel = -1;
  if constexpr (kSdDetectOn) o.cdLevel = digitalRead(SD_CD_PIN);
  o.probes = s_probeN;
  o.probeFail = s_probeFail;
  o.failLastMs = s_failLastMs;
  o.failMaxMs = s_failMaxMs;
  o.failAvgMs = s_probeFail ? s_failSumMs / s_probeFail : 0;
  o.rmLastMs = s_rmLastMs;
  o.rmMaxMs = s_rmMaxMs;
#if DBG_CMDS
  o.heapMax = s_probeHeapMax;
#else
  o.heapMax = 0;
#endif
  o.bounce = s_cdBounce;
  o.sim = s_simCnt;
#if SKIP_TEST_CMDS
  o.simPend = s_sim;
#else
  o.simPend = 0;
#endif
}

#if SKIP_TEST_CMDS
bool SdMedia::dbgInject(MediaEvent ev) {
  if (ev == MediaEvent::None || s_sim) return false;
  s_sim = (uint8_t)ev;
  return true;
}
#endif

int SdMedia::openDir(const char* path) {
  Guard g;
  if (!g.ok || !s_mounted) return -1;
  for (int i = 0; i < kDirHandles; i++) {
    if (s_dirs[i].isOpen()) continue;
    s_dirs[i] = s_sd.open(path, O_RDONLY);
    if (!s_dirs[i].isOpen() || !s_dirs[i].isDir()) {
      s_dirs[i].close();
      if (!probe()) noteError("open dir");
      return -1;
    }
    return i;
  }
  return -1;
}

void SdMedia::closeDir(int h) {
  Guard g;
  if (g.ok && h >= 0 && h < kDirHandles) s_dirs[h].close();
}

int SdMedia::nextEntry(int h, MediaEntry& e) {
  Guard g;
  if (!g.ok || !s_mounted || h < 0 || h >= kDirHandles || !s_dirs[h].isOpen()) return -1;
  FsFile f;
  if (!f.openNext(&s_dirs[h], O_RDONLY)) {
    if (probe()) { okOp(); return 0; }  // справжній кінець каталогу
    noteError("dir");
    return -1;
  }
  size_t n = f.getName(e.name, sizeof e.name);
  e.nameOk = n > 0 && n < sizeof e.name;
  if (!e.nameOk) e.name[0] = 0;
  e.isDir = f.isDir();
  e.hidden = f.isHidden();
  f.close();
  okOp();
  return 1;
}

void SdMedia::info(MediaInfo& o) {
  o = MediaInfo{};
  o.present = s_present;
  o.mounted = s_mounted;
  o.cdPin = kSdDetectOn ? SD_CD_PIN : -1;
  o.cdRaw = kSdDetectOn ? (int)s_cdRaw : -1;
  o.errStreak = s_errStreak;
  o.errTotal = s_errTotal;
  o.cardType = "-";
  o.fs = "-";
  if (!s_mounted) return;
  Guard g;
  if (!g.ok || !s_mounted) return;
  o.mhz = kSdSpiMhz[s_speed];
  uint8_t t = s_sd.card()->type();  // 1=SD1, 2=SD2, 3=SDHC/SDXC
  o.cardType = t == 1 ? "SD1" : t == 2 ? "SD2" : t == 3 ? "SDHC/SDXC" : "?";
  uint8_t ft = s_sd.fatType();      // 16, 32, 64=exFAT
  o.fs = ft == 64 ? "exFAT" : ft == 32 ? "FAT32" : ft == 16 ? "FAT16" : "?";
  o.sizeMb = s_sd.card()->sectorCount() / 2048;
}

// ============================================================ SdFileReader
// Після M3b читач використовує задача mp3 (під час відтворення app файл не чіпає).

bool SdFileReader::isOpen() const { return s_file.isOpen(); }

void SdFileReader::close() {
  Guard g;
  if (g.ok && s_file.isOpen()) s_file.close();
}

bool SdFileReader::open(const char* path) {
  close();
  failed_ = false;
  pos_ = size_ = 0;
  Guard g;
  if (!g.ok || !s_mounted) { failed_ = true; return false; }
  s_file = s_sd.open(path, O_RDONLY);
  if (!s_file.isOpen() || !s_file.isFile()) {
    s_file.close();
    failed_ = true;
    return false;
  }
  size_ = (uint32_t)s_file.fileSize();
  return true;
}

size_t SdFileReader::read(void* dst, size_t n) {
  Guard g;
  if (!g.ok || !s_mounted || !s_file.isOpen()) { failed_ = true; return 0; }  // носій зник: без очікувань
  int r = s_file.read(dst, n);
  if (r < 0 || (r == 0 && pos_ < size_)) {
    failed_ = true;
    noteError("read");
    return 0;
  }
  pos_ += (uint32_t)r;
  okOp();
  return (size_t)r;
}

bool SdFileReader::seek(uint32_t p) {
  Guard g;
  if (!g.ok || !s_mounted || !s_file.isOpen()) { failed_ = true; return false; }
  if (!s_file.seekSet(p)) return false;
  pos_ = p;
  return true;
}