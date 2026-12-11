#pragma once
#include <stddef.h>
#include <stdint.h>

#include "media/playlist.h"

// M11c2a (оновлено M12b). Адаптери Playlist → accessor-и list_codec.h (контракт v6: LIST / FLIST). Лише читання арени: носій не чіпається,
// heap не використовується, нових буферів немає (імʼя копіюється прямо в буфер викликача).
// Імена в арені вже без «.mp3» (як у META). Обрізання до 96 Б (трек) / 48 Б (папка) по межі UTF-8 робить list_codec.h
// (Utf8::copySafe) — адаптер лише не дає імені довшому за буфер зробити запис «порожнім» (Playlist::*NameClip обрізає за байтами).
namespace PlaylistLists {

// Імена треків. num — номер з 1 (як у TRACK при SCOPE=0); Playlist індексується з 0.
// Складність: Playlist::trackName(i) = бінарний пошук папки O(log F) + прохід по іменах папки до треку i: O(позиція в папці),
// кожен крок = strlen імені. Найгірше — один великий каталог: ≈ N кроків на ім'я.
class Names {
 public:
  explicit Names(const Playlist& pl) : pl_(pl) {}
  bool trackName(uint16_t num, char* out, size_t cap) const {
    if (num < 1 || num > pl_.tracks()) return false;
    return pl_.trackNameClip((uint16_t)(num - 1), out, cap);
  }

 private:
  const Playlist& pl_;
};

// M12b (контракт v6). Записи FLIST = папки Playlist, які «видаються»: (а) мають ≥1 власний трек; (б) проміжні — count = 0, але десь нижче
// (у піддереві, до першого запису з глибиною ≤ власної) є папка з треком; (в) корінь (запис без батька), якщо в списку є хоч один трек.
// Порожні гілки (папки без власних треків і без таких нащадків) не видаються. Порядок = порядок записів Playlist (pre-order).
// k — номер запису FLIST з 1. Для проміжної папки firstTrack = folderFirst+1: вона збігається з першим треком наступного видаваного запису,
// бо між ними треків не додавалось (трек додається лише в останню папку).
// Запис k шукається лінійно по записах Playlist; курсор (останній k → індекс папки) робить послідовні виклики k, k+1, … O(1) амортизовано
// (збирач сторінки викликає саме так). Перший виклик сторінки — O(F); перевірка «є треки нижче» — O(довжина ланцюга проміжних папок) для
// даних скану (перший нащадок проміжної папки сам має треки або є проміжним), O(піддерево) лише для порожніх гілок, яких скан не створює.
class Folders {
 public:
  explicit Folders(const Playlist& pl) : pl_(pl) {}

  // Чи видається папка f записом FLIST.
  bool emitted(int f) const {
    const int nf = (int)pl_.folders();
    if (f < 0 || f >= nf) return false;
    if (pl_.folderTracks(f)) return true;
    if (pl_.folderParent(f) < 0) return pl_.tracks() > 0;  // корінь: завжди, якщо є хоч один трек
    const uint8_t d = pl_.folderDepth(f);
    for (int g = f + 1; g < nf && pl_.folderDepth(g) > d; g++)
      if (pl_.folderTracks(g)) return true;
    return false;
  }

  // Кількість записів FLIST (корінь + проміжні + папки з треками). O(F).
  uint16_t count() const {
    uint16_t n = 0;
    for (int f = 0; f < (int)pl_.folders(); f++)
      if (emitted(f)) n++;
    return n;
  }

  bool folder(uint16_t k, uint8_t& depth, uint16_t& firstTrack, uint16_t& cnt, char* name, size_t cap) const {
    if (k < 1) return false;
    int f;
    uint16_t j;
    if (curK_ && k >= curK_) { f = curF_; j = curK_; }  // продовжуємо з курсору
    else { f = -1; j = 0; }
    while (j < k) {
      f++;
      if (f >= (int)pl_.folders()) return false;
      if (emitted(f)) j++;
    }
    curF_ = f;
    curK_ = k;
    depth = pl_.folderDepth(f);
    firstTrack = (uint16_t)(pl_.folderFirst(f) + 1);  // з 1
    cnt = pl_.folderTracks(f);
    return pl_.folderNameClip(f, name, cap);
  }

 private:
  const Playlist& pl_;
  mutable int curF_ = -1;
  mutable uint16_t curK_ = 0;
};

}  // namespace PlaylistLists

