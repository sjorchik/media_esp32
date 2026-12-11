// Unit-тести M7b на ПК: SCOPE — набір навігації = папка поточного треку (media/scope + ShufNav::setRange + Playlist)
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "media/playlist.h"
#include "media/scope.h"
#include "media/shuffle.h"

static uint32_t s_state = 777u;
static uint32_t rng() {
  s_state ^= s_state << 13;
  s_state ^= s_state >> 17;
  s_state ^= s_state << 5;
  return s_state;
}
void setUp(void) { s_state = 777u; }
void tearDown(void) {}

static uint16_t s_hist[64];
static const uint16_t kNone = Shuffle::kNone;

// Розкладка тестового носія (індекси треків з 0; скан додає файли каталогу до його підкаталогів):
//   /      : 0..2   (A,B,C)            папка 0, 3 треки
//   /X     : 3..7   (5 треків)         папка 1
//   /X/Y   : 8..9   (2 треки)          папка 2
//   /Z     : 10     (1 трек)           папка 3
//   /E     : порожня батьківська (0 треків) → /E/F: 11..14 (4 треки)   папки 4 (0 треків) і 5
// Усього 15 треків, 6 папок (одна без треків).
struct Disk {
  Playlist pl;
  Disk() {
    pl.clear();
    addDir(0xFFFF, "", 3);
    addDir(0, "X", 5);
    addDir(1, "Y", 2);
    addDir(0, "Z", 1);
    addDir(0, "E", 0);
    addDir(4, "F", 4);
  }
  void addDir(uint16_t parent, const char* name, int n) {
    TEST_ASSERT_TRUE(pl.addFolder(parent, name, strlen(name)) >= 0);
    for (int i = 0; i < n; i++) {
      char t[8];
      t[0] = 't';
      t[1] = (char)('0' + pl.tracks() / 10);
      t[2] = (char)('0' + pl.tracks() % 10);
      t[3] = 0;
      TEST_ASSERT_TRUE(pl.addTrack(t, 3));
    }
  }
};

// Програвач: ті самі примітиви, що в SdSource (Scope::range → ShufNav::setRange, ShufNav::commit, startAt)
struct Sim {
  Disk d;
  ShufNav nav;
  uint16_t perm[64];
  uint16_t cur = 0;
  bool scope = false;
  uint8_t rep = 0;
  bool stopped = false;

  void init(bool sc, bool shuf, uint8_t rp, uint16_t startTrack) {
    nav.init(s_hist, 64, rng);
    nav.attach(perm, d.pl.tracks());
    nav.setOn(shuf);
    scope = sc;
    rep = rp;
    cur = startTrack;
    fit();
    if (nav.on()) nav.startAt(cur);
  }
  bool fit() {  // як SdSource::fitScope
    const Scope::Range r = Scope::range(d.pl, scope, cur);
    if (r.lo == nav.rangeLo() && r.cnt == nav.rangeCnt()) return false;
    nav.setRange(r.lo, r.cnt);
    return true;
  }
  void go(const Pick& p) {  // як startTrack + commit
    if (p.to != cur) {
      cur = p.to;
      if (fit() && nav.on()) nav.startAt(cur);
    }
    nav.commit(p.act, p.to);
    stopped = false;
  }
  void setScope(bool sc) {  // як SdSource::setScope
    if (sc == scope) return;
    scope = sc;
    if (fit() && nav.on()) nav.startAt(cur);
  }
  void next() { go(nav.next(cur)); }
  void prev(bool restart = false) { go(nav.prev(cur, restart)); }
  void fjump(bool nx) {
    uint16_t to = 0;
    TEST_ASSERT_TRUE(Scope::folderJump(d.pl, cur, nx, to));
    go(nav.jump(to, nx ? 'F' : 'B'));
  }
  void endOfTrack() {  // як SdSource::onTrackEnd
    Pick p = nav.end(cur, rep);
    if (p.stop) {
      stopped = true;
      cur = p.to;
      return;
    }
    go(p);
  }
  uint16_t folderIdx() const { return (uint16_t)d.pl.folderOf(cur); }
};

static bool inFolder(const Sim& s, uint16_t t, uint16_t first, uint16_t cnt) { (void)s; return t >= first && t < first + cnt; }

static void test_layout_contiguous() {  // треки кожної папки йдуть у плейлисті підряд: окремий індекс не потрібен
  Disk d;
  TEST_ASSERT_EQUAL(15, d.pl.tracks());
  uint16_t seen = 0;
  for (int f = 0; f < d.pl.folders(); f++) {
    for (uint16_t i = 0; i < d.pl.folderTracks(f); i++) TEST_ASSERT_EQUAL(f, d.pl.folderOf((uint16_t)(d.pl.folderFirst(f) + i)));
    seen = (uint16_t)(seen + d.pl.folderTracks(f));
  }
  TEST_ASSERT_EQUAL(15, seen);
}

static void test_range_and_trackpos() {
  Disk d;
  Scope::Range r = Scope::range(d.pl, false, 6);
  TEST_ASSERT_EQUAL(0, r.lo);
  TEST_ASSERT_EQUAL(15, r.cnt);
  r = Scope::range(d.pl, true, 6);  // /X: 3..7
  TEST_ASSERT_EQUAL(3, r.lo);
  TEST_ASSERT_EQUAL(5, r.cnt);
  r = Scope::range(d.pl, true, 12);  // /E/F: 11..14 (порожня батьківська /E не збиває діапазон)
  TEST_ASSERT_EQUAL(11, r.lo);
  TEST_ASSERT_EQUAL(4, r.cnt);
  uint16_t n = 0, t = 0;
  TEST_ASSERT_TRUE(Scope::trackPos(d.pl, false, 6, n, t));  // SCOPE=0: номер у всьому списку
  TEST_ASSERT_EQUAL(7, n);
  TEST_ASSERT_EQUAL(15, t);
  TEST_ASSERT_TRUE(Scope::trackPos(d.pl, true, 6, n, t));  // SCOPE=1: 4-й у /X з 5
  TEST_ASSERT_EQUAL(4, n);
  TEST_ASSERT_EQUAL(5, t);
  TEST_ASSERT_TRUE(Scope::trackPos(d.pl, true, 0, n, t));
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_EQUAL(3, t);
  TEST_ASSERT_TRUE(Scope::trackPos(d.pl, true, 10, n, t));  // /Z: єдиний
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_EQUAL(1, t);
  TEST_ASSERT_FALSE(Scope::trackPos(d.pl, true, 15, n, t));  // поза списком
}

static void test_folder_jump_cyclic() {
  Disk d;
  uint16_t to = 0;
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 1, true, to));    // / → /X
  TEST_ASSERT_EQUAL(3, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 5, true, to));    // /X → /X/Y
  TEST_ASSERT_EQUAL(8, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 9, true, to));    // /X/Y → /Z
  TEST_ASSERT_EQUAL(10, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 10, true, to));   // /Z → /E/F (порожня /E пропущена)
  TEST_ASSERT_EQUAL(11, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 14, true, to));   // остання → перша
  TEST_ASSERT_EQUAL(0, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 2, false, to));   // перша → остання
  TEST_ASSERT_EQUAL(11, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 12, false, to));  // /E/F → /Z
  TEST_ASSERT_EQUAL(10, to);
  TEST_ASSERT_TRUE(Scope::folderJump(d.pl, 4, false, to));   // /X → /
  TEST_ASSERT_EQUAL(0, to);
  Playlist empty;
  empty.clear();
  TEST_ASSERT_FALSE(Scope::folderJump(empty, 0, true, to));
}

static void test_scope0_unchanged_crosses_folders() {  // SCOPE=0: як було — навігація по всьому списку
  Sim s;
  s.init(false, false, 0, 2);
  s.next();
  TEST_ASSERT_EQUAL(3, s.cur);  // з /: у /X
  s.init(false, false, 0, 0);
  s.prev();
  TEST_ASSERT_EQUAL(14, s.cur);  // цикл по всьому носію
  TEST_ASSERT_EQUAL(0, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(15, s.nav.rangeCnt());
}

static void test_next_prev_cyclic_in_folder() {
  Sim s;
  s.init(true, false, 0, 6);  // /X: 3..7
  const uint16_t exp[] = {7, 3, 4, 5};
  for (int i = 0; i < 4; i++) {
    s.next();
    TEST_ASSERT_EQUAL(exp[i], s.cur);
  }
  s.init(true, false, 0, 3);
  s.prev();
  TEST_ASSERT_EQUAL(7, s.cur);  // перед першим — останній папки
  s.prev();
  TEST_ASSERT_EQUAL(6, s.cur);
  s.prev(true);  // позиція > 3 с: перезапуск того самого
  TEST_ASSERT_EQUAL(6, s.cur);
  s.init(true, false, 0, 10);  // /Z: один трек — NEXT/PREV повертають його самого
  s.next();
  TEST_ASSERT_EQUAL(10, s.cur);
  s.prev();
  TEST_ASSERT_EQUAL(10, s.cur);
}

static void test_end_rep_modes_in_folder() {
  Sim s;
  s.init(true, false, 0, 8);  // /X/Y: 8..9, REP=0
  s.endOfTrack();
  TEST_ASSERT_EQUAL(9, s.cur);
  TEST_ASSERT_FALSE(s.stopped);
  s.endOfTrack();  // після останнього папки — stop; поточний = перший папки
  TEST_ASSERT_TRUE(s.stopped);
  TEST_ASSERT_EQUAL(8, s.cur);
  s.init(true, false, 1, 9);  // REP=1: повтор треку
  for (int i = 0; i < 3; i++) {
    s.endOfTrack();
    TEST_ASSERT_EQUAL(9, s.cur);
    TEST_ASSERT_FALSE(s.stopped);
  }
  s.init(true, false, 2, 9);  // REP=2: цикл папки
  s.endOfTrack();
  TEST_ASSERT_EQUAL(8, s.cur);
  TEST_ASSERT_FALSE(s.stopped);
  s.endOfTrack();
  TEST_ASSERT_EQUAL(9, s.cur);
  s.init(true, false, 0, 10);  // єдиний трек, REP=0 → stop
  s.endOfTrack();
  TEST_ASSERT_TRUE(s.stopped);
  TEST_ASSERT_EQUAL(10, s.cur);
}

static void test_end_scope0_whole_list() {  // SCOPE=0 + REP=0: стоп лише після останнього треку носія
  Sim s;
  s.init(false, false, 0, 9);
  s.endOfTrack();
  TEST_ASSERT_EQUAL(10, s.cur);  // перетнули межу папки
  s.init(false, false, 0, 14);
  s.endOfTrack();
  TEST_ASSERT_TRUE(s.stopped);
  TEST_ASSERT_EQUAL(0, s.cur);
}

static void test_fnext_fprev_set_follows_folder() {
  Sim s;
  s.init(true, false, 0, 4);  // /X
  s.fjump(true);
  TEST_ASSERT_EQUAL(8, s.cur);  // перший трек /X/Y
  TEST_ASSERT_EQUAL(8, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(2, s.nav.rangeCnt());
  s.next();
  s.next();
  TEST_ASSERT_EQUAL(8, s.cur);  // цикл у новій папці
  s.fjump(false);
  TEST_ASSERT_EQUAL(3, s.cur);
  TEST_ASSERT_EQUAL(5, s.nav.rangeCnt());
  s.fjump(false);
  TEST_ASSERT_EQUAL(0, s.cur);
  s.fjump(false);  // циклічно: перед першою — остання (/E/F)
  TEST_ASSERT_EQUAL(11, s.cur);
  TEST_ASSERT_EQUAL(4, s.nav.rangeCnt());
}

static void test_shuffle_folder_only_no_repeats() {
  Sim s;
  s.init(true, true, 2, 5);  // /X: 3..7, shuffle, REP=2
  bool played[15];
  for (int round = 0; round < 6; round++) {
    memset(played, 0, sizeof played);
    uint16_t last = s.cur;
    if (round == 0) played[s.cur] = true;  // перше коло: поточний — зіграний
    if (round > 0) {                       // нове коло: його перший ≠ останньому зіграному (старий поточний ще не зіграний)
      s.next();
      TEST_ASSERT_TRUE(s.cur != last);
      TEST_ASSERT_TRUE(inFolder(s, s.cur, 3, 5));
      played[s.cur] = true;
      last = s.cur;
    }
    int cnt = 0;
    for (int i = 0; i < 5; i++) cnt += played[3 + i];
    while (cnt < 5) {
      s.next();
      TEST_ASSERT_TRUE(inFolder(s, s.cur, 3, 5));  // ніколи не виходить із папки
      TEST_ASSERT_FALSE(played[s.cur]);            // без повторів до закінчення кола
      played[s.cur] = true;
      cnt++;
    }
  }
  TEST_ASSERT_TRUE(s.nav.eng().check());
}

static void test_shuffle_first_of_new_circle_differs_from_last() {
  for (uint32_t seed = 1; seed <= 40; seed++) {
    s_state = seed * 2654435761u + 1;
    Sim s;
    s.init(true, true, 2, 12);  // /E/F: 11..14
    for (int i = 0; i < 3; i++) s.next();  // коло з 4 завершено
    const uint16_t last = s.cur;
    s.next();                                // перший нового кола
    TEST_ASSERT_TRUE(s.cur != last);
    TEST_ASSERT_TRUE(inFolder(s, s.cur, 11, 4));
  }
}

static void test_shuffle_rep0_stops_after_circle() {
  Sim s;
  s.init(true, true, 0, 6);  // /X, REP=0
  int steps = 0;
  bool seen[15] = {false};
  seen[s.cur] = true;
  for (;;) {
    s.endOfTrack();
    if (s.stopped) break;
    TEST_ASSERT_TRUE(inFolder(s, s.cur, 3, 5));
    TEST_ASSERT_FALSE(seen[s.cur]);
    seen[s.cur] = true;
    TEST_ASSERT_TRUE(++steps <= 4);
  }
  TEST_ASSERT_EQUAL(4, steps);  // 5 треків: поточний + 4, далі stop
}

static void test_scope_change_midway_rebuilds_pool_keeps_history() {
  Sim s;
  s.init(false, true, 2, 4);  // SCOPE=0, shuffle; поточний 4 (/X)
  s.next();
  s.next();
  s.next();
  const uint16_t histCnt = s.nav.hist().count();
  const uint16_t cur = s.cur;
  s.setScope(true);  // набір = папка поточного треку; трек не змінюється
  TEST_ASSERT_EQUAL(cur, s.cur);
  const Scope::Range r = Scope::range(s.d.pl, true, cur);
  TEST_ASSERT_EQUAL(r.lo, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(r.cnt, s.nav.rangeCnt());
  TEST_ASSERT_EQUAL(1, s.nav.eng().played());          // пул перебудовано: лише поточний зіграний
  TEST_ASSERT_EQUAL(histCnt, s.nav.hist().count());    // історія для PREV не очищена
  for (int i = 0; i < 12; i++) {
    s.next();
    TEST_ASSERT_TRUE(inFolder(s, s.cur, r.lo, r.cnt));
  }
  s.setScope(false);  // назад: увесь носій, поточний знову зіграний
  TEST_ASSERT_EQUAL(0, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(15, s.nav.rangeCnt());
  TEST_ASSERT_EQUAL(1, s.nav.eng().played());
  TEST_ASSERT_TRUE(s.nav.eng().check());
}

static void test_scope_change_same_value_noop() {
  Sim s;
  s.init(true, true, 2, 4);
  s.next();
  const uint16_t pl = s.nav.eng().played();
  s.setScope(true);  // те саме значення: нічого не змінюється
  TEST_ASSERT_EQUAL(pl, s.nav.eng().played());
}

static void test_fnext_in_shuffle_rebuilds_pool() {
  Sim s;
  s.init(true, true, 2, 4);
  s.fjump(true);  // /X → /X/Y
  TEST_ASSERT_EQUAL(8, s.cur);
  TEST_ASSERT_EQUAL(8, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(2, s.nav.rangeCnt());
  TEST_ASSERT_EQUAL(1, s.nav.eng().played());  // початок нового кола у новій папці, поточний зіграний
  s.next();
  TEST_ASSERT_TRUE(s.cur == 9);  // єдиний інший трек папки
  TEST_ASSERT_TRUE(s.nav.eng().check());
}

static void test_prev_history_back_across_folder_changes_set() {
  Sim s;
  s.init(true, true, 2, 4);
  s.next();  // трек у /X
  const uint16_t before = s.cur;
  s.fjump(true);  // /X/Y
  TEST_ASSERT_EQUAL(8, s.cur);
  s.prev();  // історія: назад до треку з /X — набір знову /X
  TEST_ASSERT_EQUAL(before, s.cur);
  TEST_ASSERT_EQUAL(3, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(5, s.nav.rangeCnt());
  TEST_ASSERT_EQUAL(1, s.nav.eng().played());
}

static void test_attach_detach_reset_range() {
  Sim s;
  s.init(true, false, 0, 6);
  TEST_ASSERT_EQUAL(5, s.nav.rangeCnt());
  s.nav.detach();
  TEST_ASSERT_EQUAL(0, s.nav.rangeCnt());
  s.nav.attach(s.perm, 15);
  TEST_ASSERT_EQUAL(0, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(15, s.nav.rangeCnt());
  s.nav.setRange(100, 5);  // lo поза списком → увесь плейлист
  TEST_ASSERT_EQUAL(0, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(15, s.nav.rangeCnt());
  s.nav.setRange(12, 50);  // cnt відсікається до кінця списку
  TEST_ASSERT_EQUAL(12, s.nav.rangeLo());
  TEST_ASSERT_EQUAL(3, s.nav.rangeCnt());
  s.nav.clearRange();
  TEST_ASSERT_EQUAL(15, s.nav.rangeCnt());
  (void)kNone;
}

static void test_skip_stays_in_folder() {  // автопропуск биттого треку лишається в папці
  Sim s;
  s.init(true, false, 0, 7);
  s.go(s.nav.skip(s.cur));
  TEST_ASSERT_EQUAL(3, s.cur);  // після останнього — перший папки
  s.init(true, true, 2, 7);
  for (int i = 0; i < 10; i++) {
    s.go(s.nav.skip(s.cur));
    TEST_ASSERT_TRUE(inFolder(s, s.cur, 3, 5));
  }
}

// ---------- M12b: навігація не залежить від нумерації записів FLIST v6 (корінь, проміжні папки, порожні гілки, однакові імена) ----------
// Розкладка (індекси треків з 0): "/" (0 власних) → Music (0) → Classic (0) → Bach 0..2; Music/Rock 3..6; Music/Dead (порожня гілка);
// Music/New 7; Other (0) → New 8..9. Внутрішні індекси папок: 0 "/", 1 Music, 2 Classic, 3 Bach, 4 Rock, 5 Dead, 6 New, 7 Other, 8 New.
// (Номери записів FLIST проти внутрішніх індексів перевіряє test_list_c2a: там лінкується Folders/Utf8.)
struct V6Disk {
  Playlist pl;
  int add(int parent, const char* name, int n) {
    int f = pl.addFolder(parent < 0 ? Playlist::kNone : (uint16_t)parent, name, strlen(name));
    TEST_ASSERT_TRUE(f >= 0);
    for (int i = 0; i < n; i++) {
      char t[8];
      snprintf(t, sizeof t, "t%d", i);  // однакові імена файлів у різних папках
      TEST_ASSERT_TRUE(pl.addTrack(t, strlen(t)));
    }
    return f;
  }
  V6Disk() {
    pl.clear();
    add(-1, "/", 0);
    add(0, "Music", 0);
    add(1, "Classic", 0);
    add(2, "Bach", 3);
    add(1, "Rock", 4);
    add(1, "Dead", 0);
    add(1, "New", 1);
    add(0, "Other", 0);
    add(7, "New", 2);
  }
};

static void test_v6_nested_fnext_fprev_skip_empty_folders() {
  V6Disk d;
  TEST_ASSERT_EQUAL_UINT16(10, d.pl.tracks());
  static const uint16_t kFirsts[4] = {0, 3, 7, 8};  // Bach, Rock, New, Other/New
  uint16_t cur = 1;                                  // трек усередині Bach
  uint16_t to = 99;
  for (int i = 1; i <= 8; i++) {                     // FNEXT по колу двічі
    TEST_ASSERT_TRUE(Scope::folderJump(d.pl, cur, true, to));
    TEST_ASSERT_EQUAL_UINT16(kFirsts[i % 4], to);
    cur = to;
  }
  cur = 8;
  for (int i = 0; i < 8; i++) {                      // FPREV: від New (Other) назад по колу
    TEST_ASSERT_TRUE(Scope::folderJump(d.pl, cur, false, to));
    TEST_ASSERT_EQUAL_UINT16(kFirsts[(3 - 1 - i + 8) % 4], to);
    cur = to;
  }
}

static void test_v6_scope1_range_for_every_track_and_names() {
  V6Disk d;
  static const struct { uint16_t lo, cnt; const char* nm; } kExp[10] = {
      {0, 3, "Bach"}, {0, 3, "Bach"}, {0, 3, "Bach"}, {3, 4, "Rock"}, {3, 4, "Rock"}, {3, 4, "Rock"}, {3, 4, "Rock"},
      {7, 1, "New"}, {8, 2, "New"}, {8, 2, "New"}};
  for (uint16_t t = 0; t < 10; t++) {
    const Scope::Range r = Scope::range(d.pl, true, t);
    TEST_ASSERT_EQUAL_UINT16(kExp[t].lo, r.lo);
    TEST_ASSERT_EQUAL_UINT16(kExp[t].cnt, r.cnt);
    char nm[16];
    TEST_ASSERT_TRUE(d.pl.folderName(d.pl.folderOf(t), nm, sizeof nm));
    TEST_ASSERT_EQUAL_STRING(kExp[t].nm, nm);
    uint16_t n, total;
    TEST_ASSERT_TRUE(Scope::trackPos(d.pl, true, t, n, total));
    TEST_ASSERT_EQUAL_UINT16(t - kExp[t].lo + 1, n);
    TEST_ASSERT_EQUAL_UINT16(kExp[t].cnt, total);
    const Scope::Range all = Scope::range(d.pl, false, t);
    TEST_ASSERT_EQUAL_UINT16(0, all.lo);
    TEST_ASSERT_EQUAL_UINT16(10, all.cnt);
  }
}

static void test_v6_playfile_path_roundtrip_and_same_names() {
  V6Disk d;
  char path[128];
  for (uint16_t t = 0; t < 10; t++) {  // PLAYFILE n → trackPath; резюме NVS: шлях → індекс
    TEST_ASSERT_TRUE(d.pl.trackPath(t, path, sizeof path));
    TEST_ASSERT_EQUAL_UINT16(t, d.pl.indexOfPath(path));
  }
  TEST_ASSERT_TRUE(d.pl.trackPath(7, path, sizeof path));
  TEST_ASSERT_EQUAL_STRING("/Music/New/t0.mp3", path);
  TEST_ASSERT_TRUE(d.pl.trackPath(8, path, sizeof path));
  TEST_ASSERT_EQUAL_STRING("/Other/New/t0.mp3", path);  // однакові імена папки й файлу в різних гілках
  TEST_ASSERT_EQUAL_UINT16(Playlist::kNone, d.pl.indexOfPath("/New/t0.mp3"));
  TEST_ASSERT_EQUAL_UINT16(Playlist::kNone, d.pl.indexOfPath("/Music/Classic/t0.mp3"));  // проміжна папка без власних треків
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_layout_contiguous);
  RUN_TEST(test_range_and_trackpos);
  RUN_TEST(test_folder_jump_cyclic);
  RUN_TEST(test_scope0_unchanged_crosses_folders);
  RUN_TEST(test_next_prev_cyclic_in_folder);
  RUN_TEST(test_end_rep_modes_in_folder);
  RUN_TEST(test_end_scope0_whole_list);
  RUN_TEST(test_fnext_fprev_set_follows_folder);
  RUN_TEST(test_shuffle_folder_only_no_repeats);
  RUN_TEST(test_shuffle_first_of_new_circle_differs_from_last);
  RUN_TEST(test_shuffle_rep0_stops_after_circle);
  RUN_TEST(test_scope_change_midway_rebuilds_pool_keeps_history);
  RUN_TEST(test_scope_change_same_value_noop);
  RUN_TEST(test_fnext_in_shuffle_rebuilds_pool);
  RUN_TEST(test_prev_history_back_across_folder_changes_set);
  RUN_TEST(test_attach_detach_reset_range);
  RUN_TEST(test_skip_stays_in_folder);
  RUN_TEST(test_v6_nested_fnext_fprev_skip_empty_folders);
  RUN_TEST(test_v6_scope1_range_for_every_track_and_names);
  RUN_TEST(test_v6_playfile_path_roundtrip_and_same_names);
  return UNITY_END();
}

