#pragma once
#include <stdint.h>

#include "config.h"

// M4c1. Мінімум heap по фазах життєвого циклу джерел (DBG,heap,phases | DBG,heap,reset). Для кожної фази зберігаються
// кількість замірів, мінімум вільного heap (free) і мінімум найбільшого вільного блоку (largest), що спостерігались.
// Заміри — на межах фаз (mark) і періодично під час скану (SdSource, kHeapSamplePeriodMs); без затримок і блокувань.
// record() — чиста логіка (тестується в native); mark() бере числа з heap_caps і існує лише в Arduino-збірці.
// Статична памʼять: kN × 12 Б (M9b: kN = 17 → ≈ 0,2 КБ; +72 Б до M9).
namespace HeapPhase {

enum Phase : uint8_t {
  SdAct,      // активація SD (SourceManager::select навколо activate)
  BtAct,      // активація BT
  UsbAct,     // активація USB (open драйвера й тому + старт скану)
  UsbDrv,     // UsbVolume::open: драйвер UART2 і сеанс підняті
  UsbVol,     // UsbVolume::open: том SdFat змонтовано
  ScanStart,  // початок скану (після виділення кеша й пулу)
  ScanPeak,   // періодично під час скану
  ScanEnd,    // кінець або переривання скану (після звільнення кеша й пулу)
  Play,       // відтворення (старт треку, періодично)
  Deact,      // деактивація джерела (навколо deactivate)
  UsbClose,   // UsbVolume::close (до і після звільнення)
  // M9b/B: дрібніші фази (додано В КІНЕЦЬ: значення попередніх не змінились). Лише щоб наступний прогін показав, у якій саме частині
  // open/скану мінімум; без DBG_CMDS mark() порожній.
  UsbOpenBegin,  // UsbVolume::openBegin: обʼєкти сеансу (hw, scratch 512 Б, ProbeReport, диск, блочний пристрій) виділено, Serial2 ще ні
  UsbOpenStep,   // UsbVolume::openStep: кроки відкриття (не частіше раз на 100 мс): Serial2/драйвер, узгодження швидкості, probe
  ScanRoot,      // Scanner::start: корінь відкрито (початок каталогу)
  ScanDir,       // Scanner::descend: перехід у підпапку (відкрито ще один FsFile)
  ScanLfn,       // Scanner::advance: імʼя ≥ kHeapLfnMarkLen байтів (довгий LFN)
  ScanCache,     // UsbVolume::scanBegin/scanTune: кеш секторів виділено/змінено/віддано
  kN
};

struct Rec {
  uint32_t n;           // кількість замірів
  uint32_t minFree;     // мінімум free, Б (0xFFFFFFFF, поки замірів немає)
  uint32_t minLargest;  // мінімум largest, Б
};

const char* name(Phase p);
void record(Phase p, uint32_t freeB, uint32_t largestB);  // чиста логіка
const Rec& get(Phase p);
void reset();

// M8: у релізі (DBG_CMDS=0) mark() — порожня вставка: жодних викликів heap_caps (обхід купи під замком) під час скану й відтворення.
#if defined(ARDUINO) && DBG_CMDS
void mark(Phase p);   // заміряти heap зараз і записати у фазу p
void print();         // DBG,heap,phases: по рядку на фазу (короткі рядки)
#if ENABLE_USB_CH376
// M4c3. DBG,heap,caps[,мітка]: heap_caps для MALLOC_CAP_8BIT і MALLOC_CAP_INTERNAL (вільно, найбільший блок, мін. вільно, блоків).
void printCaps(const char* label, const char* ctx);
// M4c3. Сторож глобального min_free: раз на 100 мс; нове мінімальне значення (на ≥256 Б нижче попереднього) логується з контекстом
// (джерело, присутність, остання фаза й скільки мс тому) — так знаходиться фаза, що дала min_free. Без блокувань.
void watch(uint32_t nowMs, const char* ctx);
#endif
#else
inline void mark(Phase) {}
#endif

}  // namespace HeapPhase


