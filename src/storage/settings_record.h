#pragma once
#include <stddef.h>
#include <stdint.h>

// Запис налаштувань (M5b2, M7b): останнє джерело, shuffle, repeat, scope, autostart. Чистий модуль: без NVS, Arduino
// і FreeRTOS (збирається на ПК). CRC32 — з Resume::crc32 (storage/resume_record).
//
// Формат v2 (M7b), блоб 12 Б: [0..1] маркер 'S','T' | [2] версія=2 | [3] last_src | [4] shuf | [5] rep | [6] scope |
//   [7] autostart | [8..11] CRC32 (LE) по байтах 0..7
// Формат v1 (M5b2), блоб 10 Б: те саме без [6],[7]; CRC по байтах 0..5. Читається: scope/autostart = типові (config.h),
// SHUF/REP зберігаються. Запис завжди у v2 (ключ NVS лишається set_v1).
namespace Settings {

inline constexpr uint8_t kVersion = 2;
inline constexpr uint8_t kVersionV1 = 1;
inline constexpr size_t kBlobSizeV1 = 2 + 1 + 3 + 4;
inline constexpr size_t kBlobSize = 2 + 1 + 5 + 4;
inline constexpr uint8_t kSrcMax = 3;    // 0=немає, 1=bt, 2=sd, 3=usb
inline constexpr uint8_t kShufMax = 1;
inline constexpr uint8_t kRepMax = 2;
inline constexpr uint8_t kScopeMax = 1;
inline constexpr uint8_t kAutostartMax = 1;

struct Record {
  uint8_t version;   // версія формату (після parse)
  uint8_t lastSrc;   // 0..3
  uint8_t shuf;      // 0..1
  uint8_t rep;       // 0..2
  uint8_t scope;     // 0..1 (v1 → типове)
  uint8_t autostart; // 0..1 (v1 → типове)
};

enum class ParseErr : uint8_t { Ok, Short, Len, Magic, Version, Crc, Range };

// Записує блоб у out; повертає kBlobSize або 0 (значення поза діапазоном, мало місця в cap).
size_t serialize(uint8_t lastSrc, uint8_t shuf, uint8_t rep, uint8_t scope, uint8_t autostart, uint8_t* out, size_t cap);
inline size_t serialize(const Record& r, uint8_t* out, size_t cap) {
  return serialize(r.lastSrc, r.shuf, r.rep, r.scope, r.autostart, out, cap);
}

// Приймає v2 (12 Б) і v1 (10 Б). Відкидає: обрізаний (< 10 Б, Short) / задовгий або 11 Б (Len), чужий маркер, невідому версію
// або версію, що не відповідає довжині, поганий CRC, значення поза діапазоном.
ParseErr parse(const uint8_t* b, size_t n, Record& r);

const char* errName(ParseErr e);

}  // namespace Settings
