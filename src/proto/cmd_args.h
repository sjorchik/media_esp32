#pragma once
#include <stdint.h>

#include "proto/frame.h"
#include "proto/proto_table.h"

// Розбір і застосування аргументів команд контракту (M6b). Без Arduino/FreeRTOS — збирається в native.
namespace proto {

// Лише десяткові цифри (контракт, розд. 2): без пробілів, знаку, префіксів. Порожнє/нечислове/задовге → false.
bool parseUInt(const char* s, long& v);
// Те саме, але допускає один провідний '-' (без '+'). Для LVL.
bool parseSInt(const char* s, long& v);

enum class HelloVerdict : uint8_t { BadArg, ReadyOnly, Full };
// HELLO,<ver>: BadArg — порожнє/нечислове; ReadyOnly — чужа версія (лише READY); Full — версія збігається.
HelloVerdict helloVerdict(const char* arg, int ourVer, long& ver);

// M7b. SCOPE,<0|1> і AUTOSTART,<0|1>: лише десяткове 0 або 1 (правило те саме, що для SHUF: parseUInt, значення 0..1).
// true → v = 0/1; false → роутер відповідає ERR,bad_arg,<NAME>, нічого не застосовується.
bool parseFlag01(const char* s, uint8_t& v);

// M11c1. Адаптер строгого розбору для ListCodec::parseArgs: parseUInt (десяткові цифри, ≤100000) → uint32_t.
bool parseU32(const char* s, uint32_t& v);

// M11c1. Аргументи LIST/FLIST/PLAYFILE (розд. 4 контракту v5): ListCodec::parseArgs з parseU32.
// LIST/FLIST: a = перший 1..65535, b = кількість 1..32, has2 = true. PLAYFILE: a = n 1..65535, b = id 0..65535, has2 = id задано.
// false (не те число аргументів, не число, поза діапазоном, tooMany, інший id команди) → роутер відповідає ERR,bad_arg,<NAME>.
bool parseListCmd(CmdId id, const Msg& m, uint16_t& a, uint16_t& b, bool& has2);

// LVL,<bt|sd|usb>,<дБ>: ціле kLevelMinDb..kLevelMaxDb. false → нічого не застосовано; true → level::setDb.
bool applyLvl(const Msg& m);

}  // namespace proto

