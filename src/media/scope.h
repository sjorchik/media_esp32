#pragma once
#include <stdint.h>

#include "media/playlist.h"

// M7b: SCOPE — набір навігації для sd/usb. Чистий модуль (без SD, FreeRTOS і Arduino), тестується native.
// Папка в плейлисті — суцільний діапазон треків [folderFirst, folderFirst+folderTracks): скан спершу додає файли
// каталогу, потім заходить у підкаталоги. Тому додатковий індекс не потрібен (нова памʼять = 0).
namespace Scope {

struct Range {
  uint16_t lo;   // перший трек набору (абсолютний індекс з 0)
  uint16_t cnt;  // кількість треків набору
};

// folderOnly=0 → увесь плейлист; 1 → папка треку cur (якщо папку не знайдено — увесь плейлист).
Range range(const Playlist& pl, bool folderOnly, uint16_t cur);

// Дані події TRACK: folderOnly=0 → (cur+1, усього); 1 → (номер у папці з 1, треків у папці). false — трек невідомий.
bool trackPos(const Playlist& pl, bool folderOnly, uint16_t cur, uint16_t& n, uint16_t& total);

// FNEXT/FPREV: перший трек наступної/попередньої папки (циклічно). false — поточну папку не знайдено.
bool folderJump(const Playlist& pl, uint16_t cur, bool next, uint16_t& to);

}  // namespace Scope
