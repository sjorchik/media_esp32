#pragma once
#include <stddef.h>
#include <stdint.h>

#include "pins.h"  // M8/5: kSdDetectOn залежить від SD_CD_PIN

// ============================================================
//  РОЗПОДІЛ ЗАДАЧ FreeRTOS (документація)
//  Ядро 0 (PRO): BT-стек (контролер + Bluedroid; задачі BTC_TASK/BTU_TASK/BtAppT
//                створює SDK/бібліотека A2DP), link_tx (prio 3), link_rx (prio 3),
//                console (prio 2)
//  Ядро 1 (APP): audio (prio 6; тон, помпа PCM з кільця BT → AudioOut),
//                mp3 (prio 5; декодер minimp3 для SD: читає файл, декодує кадр і пише в AudioOut::write();
//                блокується на notify (Idle/Pause) або на i2s_write (Run); стек статичний, у PcmArena),
//                loopTask «app» (prio 1: виконання всіх команд, SourceManager::loop,
//                BtSource::service, скан SD; під час відтворення SD файл читає лише mp3)
//  SdFat не потокобезпечний: усі виклики SdFat серіалізує мʼютекс у sd_media.cpp; присутність картки під час
//  відтворення визначається по SD_CD_PIN (без SPI).
//  Команди з UART0 і UART1 не виконуються в своїх задачах: роутер лише валідує
//  і кладе Cmd у чергу, виконує loopTask → немає гонок за станом.
//  BT-колбеки (інші задачі) лише кладуть події в Inbox під spinlock; решту робить app.
// ============================================================

#define FW_VERSION "1.2.0"  // M12b: 1.1.1 → 1.2.0 (proto 6, depth у записі FLIST); M11f: 1.1.0 → 1.1.1 (proto 5, автовідкриття USB при вставленні); M11c2b: 1.0.0 → 1.1.0; M9: єдине місце версії прошивки (READY,<fw>,<proto>; банер релізу додає суфікс -release)
inline constexpr int kProtoVer = 6;   // proto_ver: єдине місце (M12b: 5→6, запис FLIST = <глибина>,<трек>,<кількість>,<імʼя>; M6b: 1→2, додано EQ і LVL; M6c: 2→3, видалено EQ; M7a: 3→4, BTPAIR/BTFORGET/BT,pairing,; M11c2b: 4→5, LIST/FLIST/PLAYFILE, події LISTID/LIST/FLIST, stale_list)

// ---- M7b: типові значення налаштувань, що зберігаються в NVS (set_v1, формат v2) ----
inline constexpr uint8_t kScopeDefault = 0;      // SCOPE: 0 = навігація по всьому носію
inline constexpr uint8_t kAutostartDefault = 1;  // AUTOSTART: 1 = після завантаження відновлювати останнє джерело (замінює AUTO_RESUME_SOURCE)

// ---- Прапорці збірки ----
// M8: реліз-збірка (env *_release*): -DRELEASE_BUILD=1 -DLOG_LEVEL=2. Діагностичні env цих прапорців не задають → поведінка як раніше.
#ifndef RELEASE_BUILD
#define RELEASE_BUILD 0        // 1: без DBG-команд консолі, без діагностичних модулів; UART-контракт повний
#endif
#ifndef DBG_CMDS
#define DBG_CMDS (!RELEASE_BUILD)  // 1: DBG,* на UART0 + діагностика, потрібна скриптам tools/*.py (HeapPhase, StallWatch, Diag, дзеркало TX)
#endif
#ifndef LOG_LEVEL
#define LOG_LEVEL 3            // 1=E 2=W 3=I 4=D
#endif
// M8: HEAP_PROBE=1 — ЛИШЕ для вимірювання heap реліз-збірки (env *_release_probe, НЕ прошивати кінцево): Diag::tick раз на 10 с друкує рядок
// «probe free=… largest=… min_free=…» напряму (поза LOG_LEVEL). Реліз без цього прапорця heap не вимірює (діагностики там немає).
#ifndef HEAP_PROBE
#define HEAP_PROBE 0
#endif
// M9b/A: RSM_TIMING_LOG=1 — рядок «[rsm] nvs_write key=… ok=… n=… dur_us=…» на кожен запис резюме (лише діагностика, потрібна tools/m9_longplay.py).
// Типово 0: стрес на esp32dev_usb іде з тим самим кодом шляху запису, що й M8 (вимір сам не додає навантаження на UART0 під час запису в NVS).
// 1 — лише env esp32dev_usb_longplay. Без DBG_CMDS (реліз) рядка немає за будь-якого значення.
#ifndef RSM_TIMING_LOG
#define RSM_TIMING_LOG 0
#endif
// Назва збірки для стартового банера (лише реліз): -DBUILD_ID=esp32dev_usb_release (токен без лапок)
#define BUILD_STR_(x) #x
#define BUILD_STR(x) BUILD_STR_(x)
#ifdef BUILD_ID
#define BUILD_NAME BUILD_STR(BUILD_ID)
#else
#define BUILD_NAME "?"
#endif
#ifndef DAC_MUTE_ACTIVE_HIGH
#define DAC_MUTE_ACTIVE_HIGH 0 // 0 = PCM5102 (XSMT: HIGH=звук); 1 = UDA1334A (MUTE: HIGH=мʼют)
#endif
#ifndef HAVE_DAC
#define HAVE_DAC 1             // інформативний: 0 → у лозі «DAC відсутній»
#endif
#ifndef ENABLE_USB_CH376
#define ENABLE_USB_CH376 0     // етап 4
#endif
#ifndef USB_FORCE_BAUD_REF
#define USB_FORCE_BAUD_REF 0   // M4b4: 1 — стенд (env esp32dev_usb1m): після еталона 1 Мбод 2 Мбод не пробуємо (вимір резерву). Типово 0
#endif
#define MIRROR_HB 0            // 1: дзеркалити HB в UART0
#define RELEASE_BLE_MEM 1      // esp_bt_controller_mem_release(ESP_BT_MODE_BLE) на старті
#define STUB_SD_PRESENT 0      // SD тепер справжній: старт без картки, далі hot-plug (SdMedia)
#define STUB_USB_PRESENT 0     // M5c4b/Q1: без CH376S usb=0 (при ENABLE_USB_CH376=1 прапорець веде драйвер); 1 — лише імітація на стенді

// ---- Консоль / лог (UART0) ----
inline constexpr uint32_t kConsoleBaud = 460800;
// M5c5: RX-буфер UART0 (виставляється до begin). Було 512 Б ≈ 11 мс при 460800: відповідь DBG,* блокує консоль на TX
// (≈1,4 мс на рядок) довше, ніж надходить наступна команда пачки → переповнення. 1472 Б = +960 Б (бюджет M5c5 ≤ 1 КБ
// разом із лічильниками консолі ≈ 32 Б). Базовий вимір: збірка з -DCONSOLE_RX_BUF=512.
#ifndef CONSOLE_RX_BUF
#define CONSOLE_RX_BUF 1472
#endif
inline constexpr size_t   kConsoleRxBuf = CONSOLE_RX_BUF;
static_assert(kConsoleRxBuf >= 256 && kConsoleRxBuf <= 2048, "kConsoleRxBuf: 256..2048 Б");
inline constexpr size_t   kConsoleLineMax = 260;
inline constexpr uint8_t  kConsoleRxHighPct = 90;   // M5c5: заповнення RX ≥ цього % ємності = «майже переповнення» (DBG,console)

// ---- Лінк із S3 (UART1) ----
inline constexpr uint32_t kLinkBaud = 921600;
inline constexpr size_t   kLinkRxBuf = 2048;
inline constexpr uint32_t kHbPeriodMs = 1000;
inline constexpr uint32_t kPartnerTimeoutMs = 3000;
inline constexpr size_t   kTxHiDepth = 8;     // STATE, ERR, READY, MEDIA, BT
inline constexpr size_t   kTxLoDepth = 12;    // TRACK, FOLDER, META (TIME — окремий слот)
inline constexpr uint32_t kTxWaitMs = 30;     // скільки send() чекає місця в черзі до фіксації втрати
inline constexpr size_t   kCmdQueueDepth = 16;

// ---- CH376S (M4a): драйвер USB-хоста, протокольний рівень ----
// УВАГА: значення нижче взяті з памʼяті про даташит CH376S (даташита в проєкті немає). Позначка
// «звірити» означає: значення треба перевірити за даташитом або на залізі. Рівень впевненості
// вказано в таблиці звіту (report_M4a.md). Невірна константа проявляється як відсутність відповіді
// або відкат швидкості, а не як пошкодження даних на диску.
inline constexpr uint8_t  kCh376Sync0 = 0x57;         // звірити: префікс команди, впевненість висока
inline constexpr uint8_t  kCh376Sync1 = 0xAB;         // звірити: висока
inline constexpr uint8_t  kCh376CmdSetBaud = 0x02;    // звірити: SET_BAUDRATE, середня
inline constexpr uint8_t  kCh376CmdReset = 0x05;      // звірити: RESET_ALL, середня
inline constexpr uint8_t  kCh376CmdCheckExist = 0x06; // звірити: CHECK_EXIST, середня-висока
inline constexpr uint8_t  kCh376CmdSetUsbMode = 0x15; // звірити: SET_USB_MODE, середня
inline constexpr uint8_t  kCh376CmdGetStatus = 0x22;  // звірити: GET_STATUS, середня
inline constexpr uint8_t  kCh376CmdDiskConnect = 0x30; // звірити: DISK_CONNECT, середня
inline constexpr uint8_t  kCh376CmdDiskMount = 0x31;   // звірити: DISK_MOUNT, середня
inline constexpr uint8_t  kCh376CheckByte = 0x55;     // байт-тест CHECK_EXIST (будь-який, для відповіді)
inline constexpr uint8_t  kCh376CheckXor = 0xFF;      // звірити: CHECK_EXIST повертає x XOR 0xFF, висока
inline constexpr uint8_t  kCh376ModeHost = 0x06;      // звірити: SET_USB_MODE хост з авто-SOF, СЕРЕДНЬО-ВИСОКА (0x05 — хост без SOF, 0x07 — з скидом шини)
inline constexpr uint8_t  kCh376RetSuccess = 0x51;    // звірити: код успіху відповіді, середня
inline constexpr uint8_t  kCh376RetAbort = 0x5F;      // звірити: код відмови відповіді, середня
inline constexpr uint8_t  kCh376IntNone = 0x00;       // звірити: GET_STATUS без події, НИЗЬКА
inline constexpr uint8_t  kCh376IntSuccess = 0x14;    // звірити: USB_INT_SUCCESS, середня
inline constexpr uint8_t  kCh376IntConnect = 0x15;    // звірити: USB_INT_CONNECT, середня
inline constexpr uint8_t  kCh376IntDisconnect = 0x16; // звірити: USB_INT_DISCONNECT, середня
inline constexpr uint8_t  kCh376ErrDiskDisc = 0x82;   // звірити: ERR_DISK_DISCON (немає диска), НИЗЬКА

inline constexpr bool     kCh376IntPin = false;       // 1: очікування подій за лінією INT (потрібен CH_INT_PIN ≥ 0); типово опитування статусу
inline constexpr size_t   kCh376RxBuf = 512;          // RX-буфер Serial2, виділяється в heap лише при старті драйвера
inline constexpr uint32_t kCh376DefaultBaud = 9600;   // швидкість після скиду (умова завдання), середня
inline constexpr uint32_t kCh376ReplyMs = 50;         // очікування однобайтової відповіді, НИЗЬКА (підбирається на залізі)
inline constexpr uint32_t kCh376ResetWaitMs = 60;     // пауза після RESET_ALL, НИЗЬКА
inline constexpr uint32_t kCh376RstPulseMs = 10;      // тривалість імпульсу RST, НИЗЬКА
inline constexpr bool     kCh376RstActiveHigh = true; // звірити: RST активний HIGH, НИЗЬКА (інакше — false)
inline constexpr uint32_t kCh376ModeWaitMs = 20;      // пауза після SET_USB_MODE, НИЗЬКА
inline constexpr uint32_t kCh376PollMs = 5;           // крок опитування статусу
inline constexpr uint32_t kCh376ConnectWaitMs = 3000; // очікування підключення і DISK_CONNECT (≤ 3 с, умова завдання)
inline constexpr uint32_t kCh376MountWaitMs = 1500;   // очікування DISK_MOUNT, НИЗЬКА
inline constexpr uint8_t  kCh376JunkMax = 16;         // сміття перед очікуваною відповіддю, байтів; далі BadReply

// Дільники SET_BAUDRATE: ГІПОТЕЗА, впевненість низька-середня, звірити на залізі (DBG,usb,baud / baudraw).
// Команда 0x02 з двома байтами: перший kCh376BaudDivPrefix (0x03, змінна — звірити), другий K.
// Швидкість = 6 000 000 / (256 − K). Поля: lo — перший байт, hi — K.
// kCh376BaudTable — усі відомі K (відкат шукає чіп на цих швидкостях і на 9600).
// kCh376NegotiateTable — порядок спроб negotiateBaud (M4b1: 1000000 → 460800 → 115200, K = FA, F3, CC; перевірено на залізі).
// Решта K лишається в kCh376BaudTable лише для ручного DBG,usb,baud,<бод>,<K>. 921600 не вмикаємо (немає точного дільника).
inline constexpr uint8_t kCh376BaudDivPrefix = 0x03;
struct Ch376BaudDiv {
  uint32_t baud;
  uint8_t lo;
  uint8_t hi;
};
inline constexpr Ch376BaudDiv kCh376BaudTable[] = {
    {2000000, kCh376BaudDivPrefix, 0xFD},
    {1500000, kCh376BaudDivPrefix, 0xFC},
    {1000000, kCh376BaudDivPrefix, 0xFA},
    {750000, kCh376BaudDivPrefix, 0xF8},
    {500000, kCh376BaudDivPrefix, 0xF4},
    {460800, kCh376BaudDivPrefix, 0xF3},
    {230400, kCh376BaudDivPrefix, 0xE6},
    {115200, kCh376BaudDivPrefix, 0xCC},
};
inline constexpr size_t kCh376BaudTableN = sizeof(kCh376BaudTable) / sizeof(kCh376BaudTable[0]);
inline constexpr Ch376BaudDiv kCh376NegotiateTable[] = {
    {1000000, kCh376BaudDivPrefix, 0xFA},  // M4b1: лише швидкості, перевірені на залізі (M4a2)
    {460800, kCh376BaudDivPrefix, 0xF3},
    {115200, kCh376BaudDivPrefix, 0xCC},
};
inline constexpr size_t kCh376NegotiateN = sizeof(kCh376NegotiateTable) / sizeof(kCh376NegotiateTable[0]);
static_assert(kCh376NegotiateN >= 1, "таблиця спроб CH376S порожня");
inline constexpr uint32_t kCh376RawWinMs = 30;  // вікно прослуховування сирих байтів (DBG,usb,baudraw)

// ---- CH376S (M4b1): файловий шар ----
// УВАГА: даташита в проєкті немає, значення — з памʼяті. Позначка (В/С/Н) — впевненість: висока / середня / низька.
// Підсумок і результат перевірки на платі — у report_M4b1.md (таблиця «Припущення з даташита») і hwcheck_M4b1.md.
inline constexpr uint8_t  kCh376CmdGetFileSize = 0x0C;   // GET_FILE_SIZE, відповідь 4 байти LE без переривання (С)
inline constexpr uint8_t  kCh376GetFileSizeArg = 0x68;   // аргумент GET_FILE_SIZE (С)
inline constexpr uint8_t  kCh376CmdRdUsbData0 = 0x27;    // RD_USB_DATA0: байт довжини, далі дані (В)
inline constexpr uint8_t  kCh376CmdSetFileName = 0x2F;   // SET_FILE_NAME: рядок, завершений 0x00 (В)
inline constexpr uint8_t  kCh376CmdFileOpen = 0x32;      // FILE_OPEN (В)
inline constexpr uint8_t  kCh376CmdFileEnumGo = 0x33;    // FILE_ENUM_GO: наступний запис переліку (В)
inline constexpr uint8_t  kCh376CmdFileClose = 0x36;     // FILE_CLOSE, аргумент 0x00 = без оновлення довжини (В)
inline constexpr uint8_t  kCh376FileCloseArg = 0x00;
inline constexpr uint8_t  kCh376CmdByteLocate = 0x39;    // BYTE_LOCATE: зсув 4 байти LE (В)
inline constexpr uint8_t  kCh376CmdByteRead = 0x3A;      // BYTE_READ: кількість 2 байти LE (В)
inline constexpr uint8_t  kCh376CmdByteRdGo = 0x3B;      // BYTE_RD_GO: продовжити після блоку (В)
inline constexpr uint8_t  kCh376CmdDiskRead = 0x54;     // DISK_READ: LBA 4 байти LE + кількість секторів 1 байт (С, лише діагностика DBG,usb,sec)
inline constexpr uint8_t  kCh376CmdDiskRdGo = 0x55;      // DISK_RD_GO: наступний блок сектора (С)
inline constexpr uint8_t  kCh376IntDiskRead = 0x1D;      // USB_INT_DISK_READ: дані блоку готові / запис переліку (В)
inline constexpr uint8_t  kCh376IntBufOver = 0x17;       // USB_INT_BUF_OVER (С)
inline constexpr uint8_t  kCh376IntDiskErr = 0x1F;       // USB_INT_DISK_ERR (С)
inline constexpr uint8_t  kCh376ErrOpenDir = 0x41;       // ERR_OPEN_DIR: відкрито каталог (В)
inline constexpr uint8_t  kCh376ErrMissFile = 0x42;      // ERR_MISS_FILE: не знайдено / кінець переліку (В)
inline constexpr uint8_t  kCh376ErrFoundName = 0x43;     // ERR_FOUND_NAME: знайдено файл, а потрібен каталог (С)
inline constexpr size_t   kCh376BlockMax = 255;          // блок BYTE_READ: до 255 Б за даташитом 5.11 і за виміром (довжина 0xFF) (В)
inline constexpr size_t   kCh376StageMax = 64;           // обмін по USB-рівню (DISK_READ, DISK_MOUNT): блок ≤ 64 Б; розмір буфера blk_ (В)
inline constexpr size_t   kCh376DirInfoLen = 32;         // запис каталогу FAT (В)
inline constexpr size_t   kCh376DirOffAttr = 11;         // зсув атрибута в записі (В)
inline constexpr size_t   kCh376DirOffSize = 28;         // зсув розміру (4 байти LE) у записі (В)
inline constexpr uint8_t  kCh376AttrHidden = 0x02;
inline constexpr uint8_t  kCh376AttrVolume = 0x08;
inline constexpr uint8_t  kCh376AttrDir = 0x10;
inline constexpr size_t   kCh376FsNameMax = 12;          // «ИМЯ8.EXT» без NUL; довгі імена чіп не підтримує (В)
inline constexpr size_t   kCh376FsPathMax = 48;          // шлях у читачі (з NUL); потрібен для повтору після збою
inline constexpr uint8_t  kCh376FsDepthMax = 8;          // елементів шляху
inline constexpr bool     kCh376FsUseInt = true;         // файлові операції чекають INT#, якщо пін підключено (DBG,usb,wait,int|poll)
inline constexpr uint32_t kCh376FsOpMs = 1000;           // тайм-аут очікування статусу одної операції (консоль ≤ 3 с)
inline constexpr uint32_t kCh376FsIntSliceMs = 20;       // скільки чекати INT, перш ніж один раз спитати GET_STATUS (запасний шлях)
inline constexpr uint32_t kCh376FsDataMs = 150;          // тайм-аут бездіяльності при прийомі блоку даних (на 9600 блок ≈ 68 мс)
inline constexpr uint32_t kCh376FsSettleBytes = 2;       // після прийому статусу чекаємо стільки байтових інтервалів: запізнілий дубль статусу встигає прийти й скидається наступною командою
inline constexpr uint32_t kCh376FsAbortMs = 100;         // очікування відповіді на FILE_CLOSE при аварійному закритті
inline constexpr uint8_t  kCh376FsReadRetries = 2;       // повторів читання/seek після збою (reopen + seek)
inline constexpr uint32_t kCh376SpinSleepUs = 100000;    // UART-читання: спін без сну не довше цього, далі 1 тік (інакше idle-задача ядра 0 голодує → WDT)
static_assert(kCh376FsPathMax >= 16 && kCh376FsPathMax <= 128, "kCh376FsPathMax: 16..128");
static_assert(kCh376FsOpMs <= 3000 && kCh376FsOpMs > kCh376FsIntSliceMs, "кожен тайм-аут консолі ≤ 3 с");

// Діагностика файлового шару (лише DBG,usb,ls|read|seek|seq)
inline constexpr uint16_t kCh376DiagLsMax = 64;          // записів у DBG,usb,ls
inline constexpr uint32_t kCh376DiagReadKbDef = 512;     // DBG,usb,read: типово, КБ
inline constexpr uint32_t kCh376DiagKbMax = 65535;
inline constexpr uint32_t kCh376DiagSeekN = 4096;        // DBG,usb,seek: типово, байтів
inline constexpr uint32_t kCh376DiagMeasMs = 10000;      // стеля часу вимірювання, мс (далі — переривання)
inline constexpr size_t   kCh376DiagChunk = 8192;        // порція read() у DBG,usb,read
inline constexpr size_t   kCh376SeqChunk = 1045;         // DBG,usb,seq: 144·320000/44100 Б на кадр MP3 320 кбіт/с
inline constexpr uint32_t kCh376SeqPeriodUs = 26122;     // тривалість кадру 1152/44100 с
inline constexpr uint32_t kCh376SeqKbDef = 256;          // типово ≈ 6,4 с відтворення
inline constexpr uint32_t kCh376SeqLagOkUs = 78000;      // допустиме відставання ≈ 3 кадри (запас вхідного буфера плеєра 3072 Б)
static_assert(kCh376RxBuf >= 64 && kCh376RxBuf <= 2048, "kCh376RxBuf: 64..2048 Б");

// ---- CH376S (M4b2): сирий доступ до секторів (usb/ch376_disk.*). УВАГА: значення з памʼяті про даташит, НЕ перевірені;
// кожне має запис у таблиці «Припущення з даташита» звіту report_M4b2.md (константа → значення → впевненість → результат на платі).
inline constexpr uint8_t  kCh376CmdDiskCapacity = 0x3E; // DISK_CAPACITY: статус 0x14, далі RD_USB_DATA0 з 4 Б (сума секторів LE). СЕРЕДНЯ-НИЗЬКА
inline constexpr uint8_t  kCh376DiskCapLen = 4;         // байтів у відповіді DISK_CAPACITY. СЕРЕДНЯ-НИЗЬКА
inline constexpr uint32_t kCh376DiskSecBytes = 512;     // розмір сектора (FAT/exFAT стандарт). ВИСОКА
inline constexpr uint32_t kCh376DiskBlkBytes = 64;      // блок DISK_READ (умова завдання M4b2, за виміром M4b1 — 64 Б). ВИСОКА
inline constexpr uint32_t kCh376DiskBlksPerSec = 8;     // блоків на сектор: 512 / 64
inline constexpr uint32_t kCh376DiskMaxSectors = 255;   // секторів в одній DISK_READ (лічильник 1 байт). СЕРЕДНЯ-НИЗЬКА, звірити на залізі
inline constexpr uint32_t kCh376DiskSecPerCmdDef = 8;   // типово секторів на команду (вимір: варіант а)
inline constexpr uint32_t kCh376DiskOpMs = 1000;        // тайм-аут статусу однієї операції (консоль ≤ 3 с)
inline constexpr uint32_t kCh376DiskDataMs = 150;       // тайм-аут бездіяльності при прийомі блоку даних
inline constexpr uint32_t kCh376DiskIntSliceMs = 20;    // зріз очікування INT перед запасним GET_STATUS
inline constexpr uint32_t kCh376DiskSettleDef = 2;      // пауза після GET_STATUS, байтових інтервалів (вимір: варіант в)
static_assert(kCh376DiskBlkBytes * kCh376DiskBlksPerSec == kCh376DiskSecBytes, "блок × блоків = сектор");
static_assert(kCh376DiskMaxSectors >= 1 && kCh376DiskMaxSectors <= 255, "лічильник секторів — 1 байт");
static_assert(kCh376DiskSecPerCmdDef >= 1 && kCh376DiskSecPerCmdDef <= kCh376DiskMaxSectors, "типова кількість секторів у межах");

// ---- CH376S (M4b2): вимірювання сирого читання (usb/ch376_diag_disk.*) ----
inline constexpr uint32_t kCh376RawChunkDef = 1045;      // rawseq: байтів на кадр за замовчуванням (MP3 320 кбіт/с)
inline constexpr uint32_t kCh376RawPeriodDefUs = 26100;  // rawseq: період кадру за замовчуванням, мкс (26,1 мс)
inline constexpr uint32_t kCh376RawKbDef = 128;          // rawspeed: КБ за замовчуванням (якщо не задано)
inline constexpr uint32_t kCh376RawKbMax = 400;          // rawspeed/rawseq: стеля обсягу (≈10 с при 40 КБ/с)
inline constexpr uint32_t kCh376RawReadSecMax = 8;       // rawread: секторів у одному виклику (буфер heap 4 КБ)
inline constexpr uint32_t kCh376RawPreUnitMax = 8192;    // rawpre: байтів у пакеті випереджального читання (стеля)
static_assert(kCh376RawChunkDef >= 1 && kCh376RawPeriodDefUs >= 1000, "параметри rawseq");

// ---- CH376S (M4b3): SdFat-том над сирими секторами (usb/ch376_blockdev.*, usb_volume*.*, usb_volume_diag.*) ----
inline constexpr uint32_t kCh376SectorsPerCmd = 8;        // секторів на одну DISK_READ у блочному пристрої (за виміром M4b2; N=255 не використовувати)
inline constexpr uint32_t kCh376MinPlayBaud = 1000000;    // мінімальна швидкість для відтворення; нижче — open() відмовляє з логом
inline constexpr uint32_t kUsbBaudRef = 1000000;          // еталонна швидкість для самоперевірки (резерв)
inline constexpr uint32_t kUsbBaudFast = 2000000;         // робоча швидкість (K=0xFD)
inline constexpr uint32_t kUsbLsDef = 40;                 // vls: записів типово
inline constexpr uint32_t kUsbLsMax = 1000;               // vls: стеля записів
inline constexpr size_t   kUsbIoChunk = 1024;             // vread: шматок читання (≈1 КБ, як у плеєра; без додаткового кешу)
inline constexpr uint32_t kUsbReadKbDef = 512;            // vread: КБ типово
inline constexpr uint32_t kUsbSeqKbDef = 256;             // vseq: КБ типово (0 у команді = до кінця файлу)
inline constexpr uint32_t kUsbKbMax = 65535;              // vread/vseq: стеля КБ
inline constexpr uint32_t kUsbReadMeasMs = 120000;        // vread: стеля часу, мс (5 МБ при 61 КБ/с ≈ 85 с)
inline constexpr uint32_t kUsbSeqMeasMs = 900000;         // vseq: стеля часу, мс (трек 5 хв і довше; консоль зайнята весь цей час)
inline constexpr size_t   kUsbLogChunk = 120;             // довге імʼя в логу ріжеться шматками по стільки байтів (рядок логу ≤ 192 Б)
static_assert(kCh376SectorsPerCmd >= 1 && kCh376SectorsPerCmd <= 8, "kCh376SectorsPerCmd: 1..8 (M4b2: більше не використовувати)");
static_assert(kCh376SectorsPerCmd <= kCh376DiskMaxSectors, "секторів на команду ≤ ліміту чіпа");
static_assert(kCh376MinPlayBaud <= kUsbBaudRef && kUsbBaudRef <= kUsbBaudFast, "швидкості: мін ≤ еталон ≤ робоча");
static_assert(kUsbIoChunk >= 64 && kUsbIoChunk <= 4096, "kUsbIoChunk: 64..4096");
static_assert(kUsbLogChunk >= 32 && kUsbLogChunk <= 150, "kUsbLogChunk: 32..150 (рядок ≤ 192 Б з префіксом)");

// ---- Аудіо ----
inline constexpr uint32_t kDefaultRate = 44100;
inline constexpr uint32_t kFadeMs = 8;          // fade-in / хвіст fade-out
inline constexpr uint32_t kMuteSettleMs = 10;   // після мʼюту
inline constexpr uint32_t kUnmuteSettleMs = 10; // після анмʼюту
inline constexpr size_t   kChunkFrames = 128;
inline constexpr int      kI2sDmaCount = 8;
inline constexpr int      kI2sDmaLen = 128;     // кадрів на буфер
inline constexpr float    kToneAmpl = 0.25f;

// ---- Цифровий рівень виходу (M6a) ----
// Послаблення в PCM до I2S. Порядок: декодування → рівень → одне насичення → I2S.
// Цифровий рівень (аналог output_trim на S3): лише послаблення, цілі дБ, три слоти за джерелами.
inline constexpr int      kLevelMinDb = -40;
inline constexpr int      kLevelMaxDb = 0;
inline constexpr int      kLevelDefaultDb = 0;      // 0 дБ = блок не чіпається (поведінка не змінюється)
inline constexpr uint32_t kLevelRampMs = 10;        // рампа на весь діапазон коефіцієнта 0→1
inline constexpr int32_t  kLevelRampFrames = (int32_t)(kDefaultRate * kLevelRampMs / 1000);  // 441 кадр @44,1 кГц
static_assert(kLevelMinDb < kLevelMaxDb && kLevelMaxDb == 0, "рівень лише послаблює: максимум 0 дБ");
static_assert(kLevelDefaultDb >= kLevelMinDb && kLevelDefaultDb <= kLevelMaxDb, "типовий рівень у діапазоні");
static_assert(kLevelRampFrames >= 1, "рампа має бути ≥ 1 кадру");

// ---- Потік PCM (BT → AudioOut) ----
inline constexpr size_t   kBtRingBytes = 16384;     // степінь двійки; ≈93 мс при 44,1 кГц стерео
static_assert((kBtRingBytes & (kBtRingBytes - 1)) == 0, "kBtRingBytes має бути степенем двійки");
inline constexpr size_t   kBtPrebufferBytes = 4096; // ≈23 мс перед стартом/після underrun
inline constexpr size_t   kPumpBytes = 1024;        // порція читання кільця
inline constexpr uint32_t kPcmWriteTimeoutMs = 40;  // ліміт блокування AudioOut::write
inline constexpr uint32_t kPumpIdleMs = 10;         // таймаут очікування в задачі audio

// ---- Спільна область PCM/MP3 (M3b): розкладка і розрахунок — pcm_arena.h, mp3_player.cpp ----
inline constexpr size_t   kDecStackBytes = 20480;   // статичний стек задачі mp3 (scratch minimp3 ≈ 16,3 КБ + запас)
inline constexpr size_t   kDecInBytes = 6144;       // вхідний буфер читання файлу
inline constexpr size_t   kDecInRefill = 3072;      // докачувати, коли лишилось менше (≥ 2 макс. кадрів 2×1441 Б)
inline constexpr size_t   kPcmArenaBytes = 38400;   // ≥ sizeof(SdSet) = 37904 (static_assert у mp3_player.cpp)
static_assert(kPcmArenaBytes >= kBtRingBytes, "область має вміщати BT-кільце");
inline constexpr uint32_t kDmaFrames = (uint32_t)kI2sDmaCount * kI2sDmaLen;  // глибина DMA, кадрів (≈23 мс при 44,1 кГц)
inline constexpr uint32_t kUnderTolUs = 1000;       // допуск оцінки underrun, мкс
inline constexpr uint32_t kDecStopWaitMs = 1500;    // скільки app чекає відповіді задачі mp3 (Stop/Pause)
inline constexpr uint32_t kDecJunkMax = 131072;     // байтів без жодного кадру → decode_fail
inline constexpr uint32_t kDecBadRunMax = 256;      // недекодованих проходів підряд → decode_fail
inline constexpr uint32_t kTimeEventMs = 1000;      // період події TIME під час play

// ---- Bluetooth ----
inline constexpr const char* kBtDeviceName = "Media Module";
// M2b: політика фіксована — BT активний (connectable, реконект) лише при src=bt; в усіх інших станах
// розрив + non-connectable/non-discoverable. Макроси нижче лишено для сумісності й більше не діють.
#ifndef BT_DISCONNECT_ON_DEACTIVATE
#define BT_DISCONNECT_ON_DEACTIVATE 1  // (не використовується)
#endif
#ifndef BT_RECONNECT_WHILE_INACTIVE
#define BT_RECONNECT_WHILE_INACTIVE 0  // (не використовується)
#endif
#ifndef BT_OPTIMISTIC_PAUSE
#define BT_OPTIMISTIC_PAUSE 1          // 1: після нашого PAUSE одразу показувати pause (телефон звітує ≈4,3 с)
#endif
inline constexpr uint32_t kBtOptimisticPauseMs = 6000;      // скільки чекаємо підтвердження паузи від телефона
inline constexpr uint8_t  kBtReconnectMaxTries = 5;
inline constexpr uint32_t kBtBootReconnectDelayMs = 2000;   // дати телефону підключитись самому
inline constexpr uint32_t kBtLossReconnectDelayMs = 3000;   // після втрати звʼязку
inline constexpr uint32_t kBtReconnectIntervalMs = 8000;
inline constexpr uint32_t kBtConnectTimeoutMs = 10000;
inline constexpr uint32_t kBtNameWaitMs = 1500;             // очікування імені перед BT,connected
inline constexpr uint32_t kBtMetaDebounceMs = 200;
inline constexpr size_t   kBtMetaMax = 96;                  // байтів UTF-8 на поле метаданих
inline constexpr uint32_t kBtPosNotifS = 2;                 // період AVRCP-повідомлень позиції, с
inline constexpr uint32_t kBtInactivePauseGapMs = 5000;     // мін. інтервал повторного AVRCP pause
inline constexpr uint32_t kPairWindowMs = 120000;           // вікно пари: команда BTPAIR (M7a) і DBG,bt,pair — один код
// M7a: автозабування. Лічильник рахує лише поспіль «authentication failed, status:9» (за логом бібліотеки A2DP) під час реконекту,
// який ініціював модуль, до збереженого пристрою. Таймаут і «поза зоною» його не чіпають; скидання: підключення, забування, старт BT.
inline constexpr uint8_t  kBtAuthFailForget = 2;            // скільки status:9 поспіль → забути пристрій
inline constexpr int      kBtAuthFailStatus = 9;            // значення auth_cmpl.stat, що рахується
inline constexpr uint32_t kBtAuthFailGraceMs = 2000;        // скільки після завершення спроби ще приписуємо їй запізнілу подію GAP
static_assert(kBtAuthFailForget >= 1, "поріг автозабування ≥ 1");
inline constexpr const char* kNvsKeyBtForget = "bt_forget"; // u8: 1 = ключі звʼязку треба стерти перед наступним connectable (M7a)
inline constexpr uint32_t kBtPauseBeforeDiscMs = 300;       // макс. очікування зупинки потоку після AVRCP pause перед розривом
inline constexpr uint32_t kBtPausePollMs = 20;              // крок опитування під час цього очікування
inline constexpr uint32_t kBtDiscRetryMs = 2000;            // повтор запиту розриву, якщо подія не прийшла
inline constexpr uint8_t  kBtDiscRetryMax = 3;
inline constexpr uint32_t kBtDiscPairMs = 400;              // макс. різниця часу «подія розриву» ↔ «disc_rsn»
inline constexpr uint32_t kBtDiscWaitMs = 600;              // скільки чекаємо disc_rsn (далі — вважаємо втратою звʼязку)
inline constexpr uint32_t kBtSwitchReconnectMs = 500;       // реконект, якщо src=bt повернули, поки йшов наш розрив
inline constexpr uint32_t kBtHeapAfterMs = 1500;            // через скільки після розриву/підключення логувати heap

// ---- SD (M3a) ----
#ifndef SD_CD_ACTIVE_LOW
#define SD_CD_ACTIVE_LOW 1             // 1: при вставленій картці контакт CD замкнений на GND
#endif
// M8/5: детектор картки SD (пін SD_CD_PIN у pins.h). На залізі пін 21 показує «картка є» і без картки, тому типово ВИМКНЕНО: наявність
// картки визначає спроба монтування (при завантаженні, при SRC,sd, періодично kSdProbeIntervalMs, поки src=off або SD активне; під BT/USB
// не опитується). 1 — поведінка до M8/5 (card-detect по піну). Вмикати лише коли CD працює: -DSD_CARD_DETECT=1.
#ifndef SD_CARD_DETECT
#define SD_CARD_DETECT 0
#endif
inline constexpr bool kSdCardDetect = SD_CARD_DETECT != 0;
inline constexpr bool kSdDetectOn = kSdCardDetect && SD_CD_PIN >= 0;  // ефективний режим: детектор увімкнено і пін існує
inline constexpr uint8_t  kSdSpiMhz[] = {20, 10, 4};   // сходинки частоти VSPI (відкат при помилках)
inline constexpr uint8_t  kSdSpiSteps = sizeof(kSdSpiMhz);
inline constexpr uint8_t  kSdErrStepDown = 2;          // кожні N помилок підряд — сходинка вниз (2→10, 4→4 МГц)
inline constexpr uint8_t  kSdErrUnmount = 5;           // помилок підряд — відмонтування
inline constexpr uint32_t kSdDebounceMs = 100;         // антидребезг card-detect
inline constexpr uint32_t kSdProbeIntervalMs = 3000;   // M8/5: інтервал опитування (спроба монтування / проба сектора), коли детектор вимкнено
inline constexpr uint32_t kSdProbeActiveMs = 1000;     // M8/5: успішне читання не давніше за це = картка жива, пробу сектора пропускаємо (відтворення)
inline constexpr uint32_t kSdProbeWarnMs = 300;        // M8/5: спроба довша за це → один LOGW (блокує app; рішення — у звіті M8)
inline constexpr uint8_t  kSdPollFails = 1;            // невдалих проб підряд = картку вийнято (проба = два читання сектора 0 підряд)
inline constexpr uint32_t kSdRemountMs = 3000;         // пауза між невдалими mount, поки CD каже «картка є»
inline constexpr uint8_t  kSdScanRetries = 2;          // автоповтори скану після помилки читання
inline constexpr uint32_t kSdLockWaitMs = 1000;        // очікування мʼютекса SdFat у poll()/mount (читання ≤ ~300 мс)
inline constexpr uint32_t kCardLossGraceMs = 400;      // M5c3: збій читання/скану може бути наслідком виймання картки — вердикт відкладається на цей час, поки антидребезг видасть Removed
static_assert(kCardLossGraceMs >= kSdDebounceMs + 100, "kCardLossGraceMs має покривати антидребезг card-detect + очікування мʼютекса");

inline constexpr size_t   kPlaylistArenaBytes = 16384; // ОДНА статична арена плейлиста (кратна 4, ≤ 65535)
inline constexpr int      kScanMaxDepth = 5;           // корінь = рівень 0; глибші каталоги ігноруються (M12b: 3 → 5; Scanner::Level стиснуто до 3 Б, +2 FsFile у sd_media)
inline constexpr size_t   kMediaNameMax = 256;         // буфер імені запису (UTF-8 + NUL)
inline constexpr size_t   kScanPathMax = 256;          // буфер шляху під час скану
inline constexpr uint32_t kScanSliceMs = 15;           // порція скану за ітерацію loopTask
// ---- M4b4: USB як джерело (лише при ENABLE_USB_CH376=1) ----
inline constexpr uint32_t kUsbLockWaitMs = 1500;       // очікування мʼютекса USB-тому (читання шматка ≤ ~40 мс на 1 Мбод, відкриття — до секунд, але без читачів)
inline constexpr uint32_t kDbgPinWaitMs = 100;         // M8: скільки deactivate() чекає, поки консольна DBG-команда відпустить закріплений обʼєкт USB; далі обʼєкт знищується відкладено
inline constexpr uint32_t kUsbScanWarnMs = 8000;       // скан довший → LOGW (варіанти прискорення — у звіті)
// Зворотний бік: decodeLoop докачує вхід до повних kDecInBytes (≈3–5 КБ за раз). На USB (≈83 КБ/с) це 40–65 мс при DMA-запасі ≈23 мс → underrun.
// Для USB докачування добирає буфер лише до kDecInRefill+128 і не більше цього числа за виклик (страховка). 0 = без обмеження (SD).
inline constexpr size_t   kUsbFillMaxBytes = 1536;
inline constexpr int      kUsbDirHandles = kScanMaxDepth + 1;  // одночасно відкритих каталогів скану (як у SdMedia)
inline constexpr uint32_t kReadSliceMs = 15;           // порція DBG,sdread
// ---- M4c1: швидкість скану USB, діагностика heap (код лише при ENABLE_USB_CH376) ----
// M4c3: кеш секторів (LRU, heap лише на час скану) дає скан 1170 треків за ≈3 с; режими 1–2 і 4–5 (USB_SCAN_STAGE) прибрано як мертві.
inline constexpr uint8_t  kUsbScanCacheSlots = 8;                              // слотів кешу секторів (8 × 512 Б = 4 КБ heap лише на час скану)
inline constexpr uint8_t  kUsbScanReadAhead = 1;                               // секторів за одну DISK_READ при читанні каталогу
inline constexpr uint32_t kUsbScanHeapReserve = 8192;                          // скан не залишає heap нижче цього: кеш секторів зменшується (8→4→2→0 слотів)
inline constexpr uint32_t kUsbPreActivateFreeHeap = 18000;                       // BT→USB: чекати, поки free ≥ цього (пам'ять BT звільняється ≈1,5 с після розриву A2DP)
inline constexpr uint32_t kUsbBtSettleMaxMs = 4500;                           // M4c3: BT→USB: чекати, поки BT-лінк (реконект/розрив) заспокоїться; пік підключення ≈10–14 КБ не має збігатись із відкриттям USB
inline constexpr uint32_t kUsbPreActivateWaitMs = 4000;                        // ...але не довше (потім активуємо як є; кеш скану адаптується до heap)
inline constexpr uint32_t kUsbScanHeapHyst = 2048;                              // запас при розширенні кешу (гістерезис, щоб не гойдатись)
// M9b/B: стискати кеш секторів ВЖЕ при free < kUsbScanHeapReserve + kUsbScanShrinkGuard, а не на самій межі резерву: реакція (loop ≈ 15–60 мс) не має
// починатись на 8 КБ, бо пік BT-реконекту (≈10–14 КБ за десятки мс) ще встигає штовхнути глобальний min_free нижче 8 КБ.
inline constexpr uint32_t kUsbScanShrinkGuard = 2048;
// M9b/B: запас під підключення телефона ПІД ЧАС скану (BT неактивний, але телефон підключається попри non-connectable). Журнал виділень
// (esp32dev_usb_heaptrace, m5c5 seed 2, велика флешка) показав: BTU_TASK виділяє 4096 + 660 Б (+90 Б btCon) = 4 846 Б, free 11 476 → 6 688 Б,
// min_free 6 644. Резерв кешу скану = kUsbScanHeapReserve + kUsbScanBtSpike: кеш стискається раніше, і після підключення телефона free лишається ≥ 8192.
// ВИМІРЯНА ЦІНА резерву 5120 Б (m5c5 seed 2, велика флешка): прогін 1960 с замість ≈900 с, 47 циклів із 300 FAIL (було 0), а min_free не зріс
// (7 744 Б, фаза usb-ostep, не скан). Тому за замовчуванням 0 (резерв вимкнено); механізм лишено параметричним для дешевшого способу.
inline constexpr uint32_t kUsbScanBtSpike = 0;
// M9b/B: перед відкриттям USB (BT→USB) чекати «тиші» BT-лінку: не менше стільки мс від останньої події підключення/розриву/спроби (і linkBusy()==0).
// Причина (m5c5 300 циклів з телефоном): через 6 мс після BT,disconnected відкриття USB стартувало, а BT-стек ще розбирав зʼєднання → короткий пік ≈11 КБ,
// min_free 4 352 Б. Без телефона (BT вимкнений на телефоні) min_free 15 252, без BT у пулі 16 200. Очікування — у межах kUsbBtSettleMaxMs.
// M9b/B: кеш секторів скану стартує непорожнім і росте лише коли BT-лінк спокійний (не conn/connecting) не менше цього часу: реконект телефона ПІД ЧАС
// скану (BT неактивний, але телефон може підключитись) дає той самий пік ≈10–14 КБ, а kUsbBtQuietMs перечікує лише момент перед відкриттям.
inline constexpr uint32_t kUsbScanGrowCalmMs = 2000;
inline constexpr uint32_t kUsbBtQuietMs = 1500;
static_assert(kUsbBtQuietMs < kUsbBtSettleMaxMs, "kUsbBtQuietMs має вкладатись у kUsbBtSettleMaxMs");
// M9b/B: ім'я довше за стільки байтів у скані USB/SD → мітка HeapPhase::ScanLfn (довгі LFN), щоб побачити, чи вони дають мінімум.
inline constexpr size_t   kHeapLfnMarkLen = 128;
inline constexpr uint32_t kUsbScanCacheMetaBytes = 400;                        // службова частина кешу (теги, «тінь», бітова карта, обʼєкти)
inline constexpr uint32_t kScanFastWaitTicks = 1;                              // очікування черги команд app під час скану USB, тіків (замість ≈10 мс)
inline constexpr uint32_t kHeapSamplePeriodMs = 200;                           // період семплювання heap під час скану (DBG,heap,phases)
static_assert(kUsbScanCacheSlots <= 8, "кеш секторів: ≤ 8 слотів (4 КБ)");
static_assert(kUsbScanReadAhead >= 1 && kUsbScanReadAhead <= kCh376SectorsPerCmd, "читання наперед: 1..kCh376SectorsPerCmd секторів");

// ---- M4c2: присутність USB-флешки без активного USB; неблокуюче відкриття (код лише при ENABLE_USB_CH376) ----
// USB_PRESENCE_MODE: 1 — «паркування»: чіп один раз ініціалізується (host, 2 Мбод), далі UART2 вимкнено (Serial2.end) без скидання
// чіпа, а вставлення/виймання флешки видно за INT# (GPIO4, спадний фронт). 2 — запасний: чіп паркується так само, але подію шукає
// опитування раз на kUsbPresPollMs (wake → GET_STATUS → park), лише коли активне не BT. 0 — без фонової присутності (прапорець usb
// лише від open(), як у M4b4). Режим 2 вмикати лише якщо експеримент паркування (hwcheck_M4c2.md, крок «Експеримент») не пройшов.
#ifndef USB_PRESENCE_MODE
#define USB_PRESENCE_MODE 1
#endif
static_assert(USB_PRESENCE_MODE >= 0 && USB_PRESENCE_MODE <= 2, "USB_PRESENCE_MODE: 0..2");
inline constexpr uint32_t kUsbPresInitDelayMs = 2000;    // фонова ініціалізація чіпа — не раніше ніж через стільки мс після старту (READY/HB не чекають)
inline constexpr uint32_t kUsbPresInitSettleMs = 400;    // після SET_USB_MODE host чекаємо подію підключення (флешка могла стояти вже)
inline constexpr uint32_t kUsbPresInitPollMs = 20;       // ...опитуючи GET_STATUS з таким кроком
inline constexpr uint32_t kUsbPresSettleMs = 100;        // подія INT# → пауза (дребезг контакту) → обмін
inline constexpr uint32_t kUsbPresPollMs = 3000;         // режим 2: період опитування (≥ 3 с за умовою завдання)
inline constexpr uint32_t kUsbPresConnectMs = 3000;      // перевірка: очікування DISK_CONNECT і DISK_MOUNT, не довше кожного
inline constexpr uint32_t kUsbPresRetryMs = 1000;        // збій обміну/читання → повтор перевірки через
inline constexpr uint8_t  kUsbPresRetryMax = 2;          // повторів до визнання «чіп втрачено» (або флешка нечитана → Unsupported)
inline constexpr uint32_t kUsbPresReinitMs = 5000;       // чіп втрачено / не в host → повторна ініціалізація через (далі ×2)
inline constexpr uint32_t kUsbPresReinitMaxMs = 40000;
inline constexpr uint8_t  kUsbPresInitTries = 3;         // спроб ініціалізації поспіль; далі пауза до DBG,usb,pres,init (чіпа може не бути в платі)
inline constexpr uint32_t kUsbPresHeapOkBt = 20000;      // BT активне: обмін з чіпом лише якщо free ≥ цього; BT з телефоном ≈17 КБ → відкладається до виходу з BT
inline constexpr uint32_t kUsbPresStepWarnMs = 40;       // крок перевірки довший → LOGW (ціль ≤ 15–20 мс; ініціалізація і probe можуть бути довшими)
inline constexpr uint32_t kUsbOpenStepWarnMs = 100;      // крок відкриття довший → LOGW (ціль ≤ 100 мс)
static_assert(kUsbPresPollMs >= 3000, "режим 2: період опитування ≥ 3 с");
static_assert(kUsbPresHeapOkBt >= 20000, "free ≥ 20 КБ гарантує free ≥ 15 КБ після обміну (≈2,6 КБ драйвер + ≈1 КБ probe)");
inline constexpr size_t   kEvFolderNameMax = 48;       // макс. байтів назви папки в події FOLDER
inline constexpr size_t   kEvMetaFieldMax = 96;        // макс. байтів назви в META (SD: імʼя файлу без .mp3)
inline constexpr uint32_t kPrevRestartMs = 3000;       // PREV: позиція більша за це → перезапуск поточного треку
inline constexpr uint8_t  kPlayErrStop = 3;            // помилок відтворення підряд → stop (M3c)
inline constexpr uint32_t kPlayOkMs = 1000;            // трек відіграв стільки → лічильник помилок підряд скидається
inline constexpr uint8_t  kNavHist = 8;                // глибина історії переходів (лише DBG,nav)
inline constexpr uint16_t kHistLen = 32;               // кільце останніх відтворених треків (M5a), 2 Б на запис
inline constexpr size_t   kPermBytesPerTrack = 2;      // перестановка shuffle (M5a): uint16_t на трек у вільному хвості арени
inline constexpr uint16_t kShufTestMax = 256;          // DBG,shuftest: макс. N у самоперевірці (буфери на стеку)
inline constexpr uint16_t kShufTestCircles = 20;       // DBG,shuftest: кіл на кожен розмір
inline constexpr uint8_t  kDbgShufHead = 10;           // DBG,shuf: скільки елементів перестановки показувати
inline constexpr uint8_t  kDbgHistTail = 8;            // DBG,shuf: скільки останніх записів історії показувати
inline constexpr uint16_t kRngHealthSamples = 64;      // DBG,shuf: вибірка esp_random()
inline constexpr int      kDbgListDefault = 20;        // DBG,list без аргументу

// ---- ID3-теги (M3d) ----
inline constexpr size_t   kId3FrameBuf = kEvMetaFieldMax * 4;  // читається лише початок кадру (байт кодування + текст)
inline constexpr size_t   kId3WinBytes = 512;          // вікно читання файлу (скретч: буфер кадру + вікно ≤ kDecInBytes)
inline constexpr uint16_t kId3MaxFrames = 48;          // макс. переглянутих кадрів ID3v2
inline constexpr uint32_t kId3MaxReadBytes = 32768;    // макс. байтів, реально прочитаних з носія при розборі v2 (великі кадри пропускаються seek'ом)
inline constexpr uint8_t  kId3Cp1251Pct = 50;          // «схоже на cp1251»: частка байтів ≥0x80 серед не-пробільних, %
inline constexpr bool     kId3C1ForcesCp1251 = true;   // наявність байтів 0x80..0x9F у Latin1-рядку → cp1251
inline constexpr size_t   kId3DbgRaw = 12;             // скільки сирих байтів показує DBG,tag

// ---- Резюме треку й позиції (M5b1) ----
inline constexpr uint32_t kResumeSaveMs = 30000;       // M9b/D: період запису позиції під час play (було 10 с; M9b/D виміряно на залізі: 63–65 записів за 30 хв замість ≈180, але underrun не змінився: USB 26/год проти 22, SD 6 проти 8; pause/stop/зміна треку й джерела пишуть як раніше)
inline constexpr uint32_t kResumeMinStepBytes = 128;   // періодичний запис лише якщо зсув змінився ≥ цього (≈ один кадр MP3)
inline constexpr uint32_t kResumeTailGuard = 4096;     // зсув ближче до кінця файлу ігнорується (трек з початку)
inline constexpr uint32_t kResumeTailMs = 3000;        // M5c6: резюме ближче за стільки мс до кінця треку (або за кінцем файлу) → трек з початку
inline constexpr uint32_t kShortEndMs = 200;           // M5c6: сесія, що завершилась (Eof) швидше за стільки мс, вважається «миттєвою»
inline constexpr uint8_t  kShortEndRun = 3;            // ...і так стільки разів підряд → зациклення: stop + ERR замість нескінченного повтору
inline constexpr uint32_t kStallWatchMs = 3000;        // M5c6: STATE scan триває довше за стільки мс після «скан done» → один раз вивести внутрішній стан

// ---- Налаштування й захист від петлі аварій (M5b2) ----
inline constexpr uint8_t  kCrashLoopMax = 3;           // аварійних перезапусків підряд → режим захисту на цей запуск
inline constexpr uint32_t kBootStableMs = 60000;       // безперервна робота, після якої лічильник аварій → 0
#ifndef BOOT_TEST_CMDS
#define BOOT_TEST_CMDS 0       // 1: DBG,boot,crash (abort) і DBG,boot,set,<n> для перевірки на залізі; типово 0 (реліз), тести — env esp32dev_test
#endif

// ---- Зависання AudioOut після автопропуску треку (M5c1) ----
#ifndef SKIP_TEST_CMDS
#define SKIP_TEST_CMDS 0       // 1: DBG,failnext,<n>[,read|decode], DBG,media,ins|rem — штучні збої (перевірка автопропуску, hot-plug); типово 0 (реліз), тести — env esp32dev_test
#endif
#ifndef ALWAYS_MUTE_ON_TRACK_START
#define ALWAYS_MUTE_ON_TRACK_START 1   // 1: обхід M3c (мʼют на старті кожного треку); 0: діагностична збірка (-DALWAYS_MUTE_ON_TRACK_START=0)
#endif
inline constexpr bool kAlwaysMuteOnTrackStart = ALWAYS_MUTE_ON_TRACK_START != 0;  // SdSource::startTrack: mute() завжди перед стартом сесії
inline constexpr uint32_t kUnmuteWaitWarnMs = 3000;   // M5c3: Mp3Player::waitUnmuted() чекає розмʼюту довше за це → одне LOGW і лічильник у DBG,aout (лише діагностика)

// ---- Задачі ----
inline constexpr int kCoreProto = 0;
inline constexpr int kCoreAudio = 1;
inline constexpr uint32_t kStackLinkTx = 4096;
inline constexpr uint32_t kStackLinkRx = 4096;
inline constexpr uint32_t kStackConsole = 4096;
inline constexpr uint32_t kStackAudio = 4096;
inline constexpr int kPrioLink = 3;
inline constexpr int kPrioConsole = 2;
inline constexpr int kPrioAudio = 6;
inline constexpr int kPrioDecoder = 5;   // нижче за audio (6), вище за app (1)

// ---- Діагностика ----
inline constexpr uint32_t kDiagPeriodMs = 60000;

// ---- M9b/C: обмежені очікування в задачі app (раніше portMAX_DELAY) ----
inline constexpr uint32_t kLogLockWaitMs = 1000;      // Log: мʼютекс UART0; не взято → рядок відкидається (лічильник), app не стоїть
inline constexpr uint32_t kNvsLockWaitMs = 3000;      // NvsStore: мʼютекс; не взято → операція повертає false (запис повториться, читання = «немає»)
inline constexpr uint32_t kAudioUnmuteRetryWaitMs = 100;  // повтор unmute() з циклу app: коротке очікування мʼютекса, щоб app не стояла
inline constexpr uint32_t kAudioUnmuteRetryGapMs = 250;   // пауза між повторами
inline constexpr uint8_t  kAudioUnmuteRetryMax = 5;       // скільки повторів; далі здаємось (DAC лишається замʼюченим до наступної зміни стану/треку)
inline constexpr uint32_t kAudioUnmuteLockWaitMs = 2000;  // AudioOut::unmute(): мʼютекс, коли DAC ще замʼючений (див. примітку в audio_out.cpp)




