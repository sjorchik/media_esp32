#pragma once
#include <stdint.h>

#include "core/types.h"

// Єдине місце формування подій WROOM → S3. Потокобезпечно, не блокує.
// Пріоритет: READY/STATE/MEDIA/BT/ERR — високий; TRACK/FOLDER/META/TIME — низький.
namespace Events {
void ready();
void state(SrcId src, PlayState st, bool shuf, uint8_t rep);
void media(bool sd, bool usb);
void bt(bool connected, const char* name);
void btPairing();   // M7a: BT,pairing, (третє поле порожнє) — вікно пари відкрито
void scope(bool folderOnly);   // M7b: SCOPE,<0|1> — віддзеркалення при зміні і в повному стані
void autostart(bool on);       // M7b: AUTOSTART,<0|1> — те саме
// M7b: на час автостарту ERR,no_media не шлеться (лише лог): відмова автостарту тиха, src повертається в off.
void quietNoMedia(bool on);
void meta(const char* artist, const char* title, const char* album);
void track(uint16_t n, uint16_t total);
void folder(const char* name, uint16_t count);
void position(uint32_t posS, uint32_t durS);   // подія TIME
void err(const char* code, const char* detail = nullptr);
}  // namespace Events
