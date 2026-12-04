#pragma once
#include "config.h"

#if ENABLE_USB_CH376

#include <stddef.h>
#include <stdint.h>

#include "media/ifile_reader.h"
#include "usb/usb_volume_core.h"

// USB-том на SdFat над сирими секторами CH376S (M4b3). Увесь стан SdFat (FsVolume, FsFile) — на heap від open() до close();
// статично лише вказівники й UsbOpenInfo (≈0,15 КБ). Один відкритий файл одночасно.
// M4b4: усі публічні виклики серіалізуються одним рекурсивним мʼютексом (як у SdMedia): app (відкриття, скан, ID3 у DBG),
// задача mp3 (читання файлу під час відтворення), консоль (DBG,usb,*). Очікування — до kUsbLockWaitMs.
class FsVolume;
class FsFile;
class Ch376SdDevice;
class UsbVolume;
template <class T>
class LazySlot;

struct UsbVolInfo {
  UsbOpenFail fail = UsbOpenFail::None;
  uint32_t baud = 0;
  SelfTest selfTest = SelfTest::NotRun;
  uint32_t partStart = 0, partSectors = 0;
  uint8_t partIndex = 0;
  uint8_t fsType = 0;          // 16, 32, 64 (exFAT) — з SdFat
  uint32_t clusterBytes = 0;
  char label[12] = {0};
  uint32_t openMs = 0;
  uint32_t serial = 0;         // M4b4: серійний номер тому (BPB/exFAT); 0 = невідомий
};

struct UsbDirEntry {
  const char* name;  // UTF-8; "" якщо імʼя не вдалося прочитати
  bool nameOk, isDir, hidden;
  uint32_t size;
};
typedef void (*UsbLsFn)(const UsbDirEntry& e, void* ctx);
enum class UsbLsRes : uint8_t { Ok, NoVolume, OpenFail, NotDir, Gone, NoMemory };

class UsbFileReader final : public IFileReader {
 public:
  explicit UsbFileReader(UsbVolume& v) : v_(v) {}
  bool open(const char* path) override;
  size_t read(void* dst, size_t n) override;
  bool seek(uint32_t pos) override;
  uint32_t size() const override { return size_; }
  uint32_t pos() const override { return pos_; }
  bool isOpen() const override;
  bool failed() const override { return failed_; }
  void close() override;

 private:
  UsbVolume& v_;
  uint32_t pos_ = 0, size_ = 0;
  bool failed_ = false;
};

// M4b4: профіль перелічення каталогів під час скану (DBG,usb,vscan). Облік увімкнено лише між profBegin() і profEnd().
struct UsbScanProf {
  bool on = false;
  uint32_t openDirN = 0, openDirUs = 0, openDirMaxUs = 0;
  uint32_t nextN = 0, nextUs = 0, nextMaxUs = 0;   // виклики dirNext = FsFile::openNext
  uint32_t entries = 0, endN = 0, errN = 0;        // dirNext: 1 = запис, 0 = кінець каталогу, -1 = помилка
  uint32_t closeN = 0, closeUs = 0;
  uint32_t lockN = 0, lockWaitUs = 0, lockWaitMaxUs = 0;  // очікування мʼютекса (лише всередині openDir/openNext/closeDir і читань під час скану)
  uint32_t calls = 0, sectors = 0, cmds = 0;       // блочний пристрій: різниця за час скану
  // M4c1: звернення до секторів і кеш (знімок із SectorCache у profEnd/scanEnd)
  bool cacheOn = false;
  uint8_t cSlots = 0;
  uint32_t cReqs = 0, cUnique = 0, cWould = 0, cSeq = 0, cSame = 0, cJump = 0;
  uint32_t cHits = 0, cMiss = 0, cEvict = 0, cRa = 0;
};

class UsbVolume {
 public:
  // M4c3: обʼєкт (≈0,35 КБ) живе на heap лише поки USB потрібен (активне джерело USB, DBG,usb*): acquire() створює, drop() знищує, коли
  // нічого не відкрито. get() створює за потреби (нестача памʼяті → abort: лише діагностичні шляхи; джерело USB викликає acquire() і
  // відмовляє активацію). Мʼютекс USB-тому статичний і створюється разом з першим обʼєктом.
  static UsbVolume& get();
  static bool acquire();
  static void drop();
  static bool exists();
  static bool busy();            // сеанс відкривається/відкритий (без мʼютекса): для NvsGate
  static void installNvsGate();  // підключити замок USB до NvsStore (викликати раз у setup після NvsStore::begin)
  // M9b/B: чи BT-лінк «спокійний» (не піднімається і не піднятий): тоді кеш секторів скану може стартувати/рости. Хук ставить main.cpp
  // (usb-шар не знає про BtSource). nullptr → вважається спокійним (як до M9b).
  using CalmFn = bool (*)();
  static void setCalmHook(CalmFn f);

  // Запуск драйвера (2 Мбод з самоперевіркою, інакше 1 Мбод), розбір розділу, монтування. false — причина в out.fail
  // (і окремим логом). Після відмови все звільнено, порт закрито.
  bool open(UsbVolInfo& out);
  // M4c2: те саме по кроках для app (без блокування). openBegin — виділення і старт (false: відмова одразу, причина в out.fail);
  // openStep — один короткий крок: Pending / Done (том змонтовано, out заповнено) / Failed (все звільнено, чіп запарковано).
  // openAbort — перервати (звільняє все й паркує чіп за ≈ один крок). Кожен крок бере мʼютекс без очікування.
  bool openBegin(UsbVolInfo& out);
  OpenPoll openStep(uint32_t nowMs, UsbVolInfo& out);
  void openAbort();
  bool opening() const { return opening_; }
  // Закрити файл, розмонтувати, звільнити обʼєкти і ПАРКУВАТИ чіп (UART2 вимкнено, чіп лишається в host; M4c2). Якщо чіп до host
  // не дійшов — як раніше: скид на 9600 і Serial2.end(). Ідемпотентно.
  void close();

  bool isOpen() const { return vol_ != nullptr; }
  bool present() const;  // том відкрито і пристрій не «відсутній» (бере мʼютекс; не вдалось — false)
  // M4b4: те саме без очікування — для poll() у app: якщо чіп зайнятий читанням (мʼютекс чужий), вважаємо «присутній».
  bool presentNoWait() const;
  uint32_t serial() const { return serial_; }  // серійний номер відкритого тому (0 — немає/невідомий)
  const UsbOpenInfo* openInfo() const { return vol_ ? &ses_.info() : nullptr; }
  Ch376BlockDev* blockDev() { return ses_.dev(); }
  Ch376SdDevice* sdDevice() { return dev_; }

  // Перелік каталогу (до maxN записів, без «.» і «..»). count — передано в fn; more — є ще записи.
  UsbLsRes listDir(const char* path, uint32_t maxN, UsbLsFn fn, void* ctx, uint32_t& count, bool& more);

  // Один файл: відкрити (лише звичайний файл), читати, seek, закрити. fileRead: <0 — помилка, 0 — кінець.
  bool fileOpen(const char* path, uint32_t& size);
  int fileRead(void* dst, size_t n);
  bool fileSeek(uint32_t pos);
  bool fileIsOpen() const;
  void fileClose();

  // M4b4: перелік каталогу по одному запису (для IMedia::openDir/nextEntry). Хендли — FsFile на heap від dirOpen до dirClose,
  // до kUsbDirHandles одночасно. dirNext: 1 = запис, 0 = кінець, -1 = помилка/носій зник. name — буфер kMediaNameMax.
  int dirOpen(const char* path);
  int dirNext(int h, char* name, size_t cap, bool& nameOk, bool& isDir, bool& hidden);
  void dirClose(int h);

  void profBegin();
  void profEnd();
  const UsbScanProf& prof() const { return prof_; }

  // M4c1: тимчасові ресурси скану. scanBegin(): кеш секторів на heap (kUsbScanCacheSlots);
  // scanEnd(): знімок лічильників у профіль, звільнення кеша (ідемпотентно; і при перериванні скану).
  void scanBegin();
  void scanEnd();
  void scanTune();  // M4c1: під час скану розширює кеш секторів до kUsbScanCacheSlots, коли heap дозволяє (після BT→USB)
  // Чи тримає щось (том, файл, каталоги, кеш, порт чіпа). Для перевірки ексклюзивності після deactivate (бере мʼютекс).
  bool held() const;

  // M4c3: запис NVS бере замок USB-тому сам через NvsGate (storage/nvs_gate.h); ioLock/lockFor джерела прибрано.

  UsbFileReader& reader() { return rd_; }

#if DBG_CMDS
  // M8: безпечний доступ консолі (DBG,usb,*). Консоль працює в іншій задачі, ніж app, а app знищує обʼєкт у deactivate()/drop().
  // dbgPin() під мʼютексом тому перевіряє наявність обʼєкта й закріплює його (drop() закріпленого відмовляє; обʼєкт знищить наступний
  // deactivate). nullptr — обʼєкта немає («DBG,usb,inactive») або мʼютекс не взято. Кожен успішний dbgPin() — парний dbgUnpin().
  // На відміну від get(), НЕ створює обʼєкт (0 байт нового heap), крім create=true (лише DBG,usb,mount: ручне монтування без джерела,
  // як і раніше; обʼєкт знищить наступний deactivate USB). Лише діагностичні збірки.
  static UsbVolume* dbgPin(bool create = false);
  static void dbgUnpin();
  struct DbgSnap {
    uint32_t baud = 0, calls = 0, sectors = 0, cmds = 0, errors = 0, writes = 0;
  };
  // Знімок швидкості й лічильників блокового пристрою під мʼютексом; false — том не відкрито (blockDev()/sdDevice() були б nullptr).
  bool dbgSnap(DbgSnap& o) const;
  bool dbgResetStats();  // скинути лічильники блокового пристрою; false — том не відкрито
#endif

 private:
  friend class LazySlot<UsbVolume>;
  UsbVolume();
  bool idle() const;  // нічого не відкрито/не відкривається (без мʼютекса; викликати під ним)
  void release();
  void closeDirs();
  bool afterSession(UsbOpenFail f, uint32_t t0, UsbVolInfo& out);  // SdFat-етап і підсумок open()/openStep()

  UsbSession ses_;
  Ch376SdDevice* dev_ = nullptr;
  FsVolume* vol_ = nullptr;
  FsFile* file_ = nullptr;
  FsFile* dirs_[kUsbDirHandles] = {};
  uint32_t serial_ = 0;
  UsbScanProf prof_;
  uint32_t base0_[3] = {0, 0, 0};  // BlockDevStats (calls, sectors, cmds) на початок скану
  UsbFileReader rd_;
  IUsbOpenHw* hw_ = nullptr;  // M4c2: апаратура відкриття по кроках (heap лише на час відкриття)
  bool opening_ = false;
  uint32_t openT0_ = 0;
  uint32_t calmSince_ = 0;  // M9b/B: millis()|1, відколи BT спокійний під час скану (0 — не спокійний/невідомо)
#if DBG_CMDS
  uint32_t openMarkAt_ = 0;  // M9b/B: коли востаннє ставили HeapPhase::UsbOpenStep (≤ раз на 100 мс); лише діагностика
#endif
};

// Статична памʼять (поза FsVolume/FsFile на heap): має лишатись у межах завдання (≤ 0,3 КБ).
static_assert(sizeof(UsbOpenInfo) <= 160, "UsbOpenInfo завеликий для статичної памʼяті");

#endif  // ENABLE_USB_CH376





