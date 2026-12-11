#pragma once
#include <stddef.h>
#include <stdint.h>

// M12a. Чиста логіка «дерево папок» для скану: стек шляху, відкладена реєстрація предків, затискання глибини, чистка хвоста.
// Без SdFat, CH376S, Arduino і heap; без рекурсії. Table — «приймач» (Playlist): addFolder(parent, name, len) → індекс або -1,
// addTrack(stem, len), folders(), trimEmptyTail(), константа kNone. Глибину запису Table виводить сама (глибина батька + 1, ≤ 15).
//
// Протокол виклику (його дотримується Scanner; порядок «файли каталогу → підкаталоги»):
//   begin(t);                       // корінь «/» = рівень 0, уже відкритий, ще не зареєстрований
//   enter() / leave();              // зайшли в підкаталог / повернулися (стек рівнів 1..N-1)
//   addTrack(dirPath, stem, len);   // dirPath = шлях поточного каталогу ("/" або "/A/B"), stem без ".mp3"
//   finish();                       // кінець скану (також після переповнення): відкинути хвіст порожніх записів
//
// Правила: папка потрапляє в таблицю, коли в ній знайдено перший трек; перед нею, у порядку від кореня, реєструються всі ще
// не зареєстровані предки (count = 0, from = номер наступного треку). Гілки без треків у таблицю не потрапляють. Корінь, якщо
// є хоч один трек, завжди запис №0 (навіть коли власних треків не має). Імʼя береться з dirPath (d-та компонента = імʼя рівня d),
// тому однакові імена в різних гілках — різні записи (розрізняються позицією/батьком).
// Стек предків — N слотів (N ≤ 16, рівні 0..N-1, uint16 індекс). Каталоги глибше N-1 окремих записів не мають: їхні треки
// належать записові рівня N-1 (глибина запису затиснута; при N = 16 — «максимум 15»). Діапазон цього запису лишається суцільним,
// бо його власні треки (прохід 0) додаються до підкаталогів.
// Переповнення (addFolder/addTrack = false) → addTrack повертає false; скан зупиняє викликач, потім finish().
template <class Table, unsigned N = 16>
class FolderTree {
  static_assert(N >= 1 && N <= 16, "стек предків: 1..16 елементів");

 public:
  static constexpr unsigned kStack = N;
  static constexpr unsigned kMaxDepth = N - 1;

  void begin(Table& t) {
    t_ = &t;
    depth_ = 0;
    for (unsigned i = 0; i < N; i++) slot_[i] = Table::kNone;
  }

  void enter() {
    if (depth_ < 255) depth_++;
    if (depth_ < N) slot_[depth_] = Table::kNone;  // новий каталог цього рівня ще не зареєстрований
  }

  void leave() {
    if (depth_) depth_--;
  }

  unsigned depth() const { return depth_; }  // справжня глибина поточного каталогу (може бути > kMaxDepth)

  // false = переповнення таблиці/арени (або порушено порядок «файли до підкаталогів» — вважається помилкою викликача).
  bool addTrack(const char* dirPath, const char* stem, size_t len) {
    if (!t_) return false;
    const unsigned top = depth_ < N ? depth_ : N - 1;
    for (unsigned d = 0; d <= top; d++) {
      if (slot_[d] != Table::kNone) continue;
      const char* nm = "/";
      size_t nl = 1;
      if (d) nm = component(dirPath, d, nl);
      const int f = t_->addFolder(d ? slot_[d - 1] : Table::kNone, nm, nl);
      if (f < 0) return false;
      slot_[d] = (uint16_t)f;
    }
    // Трек потрапляє в останню додану папку: вона мусить бути папкою поточного каталогу (інакше діапазони розірвалися б)
    if ((int)slot_[top] != (int)t_->folders() - 1) return false;
    return t_->addTrack(stem, len);
  }

  void finish() {
    if (t_) t_->trimEmptyTail();
  }

 private:
  // idx-та (з 1) компонента шляху "/A/B": вказівник на початок і довжина; поза шляхом — порожня
  static const char* component(const char* path, unsigned idx, size_t& len) {
    const char* p = path;
    for (unsigned i = 1;; i++) {
      while (*p == '/') p++;
      const char* s = p;
      while (*p && *p != '/') p++;
      if (i == idx || !*p) {
        len = (i == idx) ? (size_t)(p - s) : 0;
        return s;
      }
    }
  }

  Table* t_ = nullptr;
  uint16_t slot_[N] = {};
  uint8_t depth_ = 0;
};
