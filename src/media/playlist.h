#pragma once
#include <stddef.h>
#include <stdint.h>

#include "config.h"

// Плейлист у одній статичній арені (kPlaylistArenaBytes). Лише з задачі app.
// Розкладка: знизу вгору — пул рядків (імʼя папки, далі імена її треків без ".mp3", кожне з NUL);
// зверху вниз — записи папок по 8 байт. Папка = суцільний діапазон треків (скан додає
// файли каталогу до його підкаталогів). M12a: запис = {parent, nameOff, first, count}; у parent молодші 12 біт — індекс батька,
// старші 4 — глибина папки (0 = корінь "/", ≤ 15), тож розмір запису лишився 8 Б. Записи йдуть у pre-order: батько раніше дітей;
// проміжна папка без власних треків (count = 0) є, якщо нижче неї є треки. Памʼять на трек = довжина імені + 1 + kPermBytesPerTrack:
// 2 Б на трек резервуються під перестановку shuffle (M5a) — вона лежить у вільному хвості арени
// (біля записів папок, див. permBuf()), тому нової статичної RAM не потрібно.
class Playlist {
 public:
  static constexpr uint16_t kNone = 0xFFFF;
  static constexpr uint8_t kMaxDepth = 15;  // M12a: більша глибина затискається до 15

  void clear();
  int addFolder(uint16_t parent, const char* name, size_t len);  // індекс або -1 (немає місця); глибина = глибина батька + 1 (≤ 15), корінь 0
  bool addTrack(const char* stem, size_t len);                   // у останню додану папку; false = немає місця

  uint16_t tracks() const { return nTracks_; }
  uint16_t folders() const { return nFolders_; }
  size_t used() const { return pool_ + (size_t)nFolders_ * 8 + (size_t)nTracks_ * kPermBytesPerTrack; }  // з резервом
  static constexpr size_t capacity() { return kPlaylistArenaBytes; }

  int folderOf(uint16_t track) const;                          // індекс папки або -1
  uint16_t folderFirst(int f) const;
  uint16_t folderTracks(int f) const;
  // M12a (лише читання; назовні поки не видаються — для M12b): глибина папки 0..15 і індекс батька (-1: корінь або f недійсний)
  uint8_t folderDepth(int f) const;
  int folderParent(int f) const;
  // M12a: після завершення скану відкинути хвіст записів папок без треків (лишається після переповнення: папку зареєстровано, а трек не влізло).
  // Імʼя відкинутої папки звільняється з пулу. Папки з треками й проміжні (з нащадками, що мають треки) не чіпає.
  void trimEmptyTail();
  bool folderName(int f, char* out, size_t cap) const;         // остання компонента; корінь = "/"
  bool folderPath(int f, char* out, size_t cap) const;         // "/" або "/A/B"
  bool trackName(uint16_t i, char* out, size_t cap) const;     // без розширення
  bool trackPath(uint16_t i, char* out, size_t cap) const;     // "/A/B/імʼя.mp3" — повний шлях за індексом (false, якщо не влізло в cap)
  // M11c2a (лише читання, арена не змінюється): як trackName/folderName, але довше за cap-1 байтів ОБРІЗАЄ (за байтами), а не повертає false.
  // Потрібні списку UART: імʼя довше за буфер не повинно ставати «порожнім». Межу UTF-8 далі дотримує споживач (Utf8::copySafe).
  bool trackNameClip(uint16_t i, char* out, size_t cap) const;
  bool folderNameClip(int f, char* out, size_t cap) const;
  // M5b1: індекс треку за повним шляхом у форматі trackPath() (точний збіг, регістр важливий, розширення ".mp3");
  // без буферів і виділень. kNone, якщо такого треку немає.
  uint16_t indexOfPath(const char* path) const;

  // Буфер перестановки на tracks() елементів (uint16_t) у зарезервованому хвості арени.
  // Чинний лише після завершення скану (розташування залежить від кількості папок і треків); nullptr, якщо треків немає.
  uint16_t* permBuf();

 private:
  size_t freeBytes() const;
  uint16_t nTracks_ = 0, nFolders_ = 0;
  size_t pool_ = 0;
};

