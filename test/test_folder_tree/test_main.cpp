// M12a: модель «дерево папок» в арені (без зміни кадрів). Чиста логіка FolderTree (sources/folder_tree.h) + Playlist::depth/trimEmptyTail
// + інтеграція зі справжнім Scanner на фейковому носії. Без Arduino, без heap-викликів у перевірюваній логіці.
// Playlist лінкується як у наявних наборах native (src/media/playlist.cpp у build_src_filter); арена одна статична, тож усі тести
// користуються одним обʼєктом g_pl і починають із clear().
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <unity.h>

#include "media/imedia.h"
#include "media/playlist.h"
#include "media/playlist_lists.h"
#include "media/scanner.h"
#include "proto/list_codec.h"
#include "sources/folder_tree.h"

void setUp() {}
void tearDown() {}

namespace {

Playlist g_pl;

// ---- Помічник: веде шлях поточного каталогу так, як це робить Scanner (path_ + enter/leave) ----
struct Walk {
  FolderTree<Playlist> t;  // N = 16: стек предків ≤ 16
  char path[320];
  unsigned mark[40];
  unsigned n;
  void begin() {
    g_pl.clear();
    t.begin(g_pl);
    path[0] = 0;
    n = 0;
  }
  void down(const char* name) {
    mark[n++] = (unsigned)strlen(path);
    strcat(path, "/");
    strcat(path, name);
    t.enter();
  }
  void up() {
    path[mark[--n]] = 0;
    t.leave();
  }
  bool file(const char* stem) { return t.addTrack(path[0] ? path : "/", stem, strlen(stem)); }
  void end() { t.finish(); }
};

// Інваріанти таблиці: pre-order, батько = найближчий попередній із глибиною d-1, from = Σ count попередніх (діапазони суцільні й упорядковані),
// Σ count = кількість треків, корінь першим, глибина ≤ 15, кожен трек належить рівно одній папці.
void checkTree(const Playlist& pl) {
  uint32_t sum = 0;
  for (int i = 0; i < (int)pl.folders(); i++) {
    TEST_ASSERT_EQUAL_UINT32(sum, pl.folderFirst(i));
    sum += pl.folderTracks(i);
    const uint8_t d = pl.folderDepth(i);
    TEST_ASSERT_TRUE(d <= 15);
    if (i == 0) {
      TEST_ASSERT_EQUAL_UINT8(0, d);
      TEST_ASSERT_EQUAL_INT(-1, pl.folderParent(0));
      char nm[8];
      TEST_ASSERT_TRUE(pl.folderName(0, nm, sizeof nm));
      TEST_ASSERT_EQUAL_STRING("/", nm);
    } else {
      TEST_ASSERT_TRUE(d >= 1);
      TEST_ASSERT_TRUE(d <= pl.folderDepth(i - 1) + 1);  // глибина зростає не більш ніж на 1 (pre-order)
      int p = -1;
      for (int j = i - 1; j >= 0; j--)
        if (pl.folderDepth(j) == d - 1) { p = j; break; }
      TEST_ASSERT_EQUAL_INT(p, pl.folderParent(i));  // батько = найближчий попередній із d-1
    }
  }
  TEST_ASSERT_EQUAL_UINT32(pl.tracks(), sum);
  for (uint16_t t = 0; t < pl.tracks(); t++) TEST_ASSERT_TRUE(pl.folderOf(t) >= 0);
}

void expectRec(const Playlist& pl, int i, const char* name, uint8_t depth, uint16_t first, uint16_t count) {
  char nm[64];
  TEST_ASSERT_TRUE(pl.folderName(i, nm, sizeof nm));
  TEST_ASSERT_EQUAL_STRING(name, nm);
  TEST_ASSERT_EQUAL_UINT8(depth, pl.folderDepth(i));
  TEST_ASSERT_EQUAL_UINT16(first, pl.folderFirst(i));
  TEST_ASSERT_EQUAL_UINT16(count, pl.folderTracks(i));
}

// ---- 1. Вкладеність ≥ 3 рівнів, треки на кожному рівні ----
void test_nested_three_levels() {
  Walk w;
  w.begin();
  TEST_ASSERT_TRUE(w.file("r1"));
  w.down("A");
  TEST_ASSERT_TRUE(w.file("a1"));
  w.down("B");
  TEST_ASSERT_TRUE(w.file("b1"));
  w.down("C");
  TEST_ASSERT_TRUE(w.file("c1"));
  TEST_ASSERT_TRUE(w.file("c2"));
  w.up(); w.up(); w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(4, g_pl.folders());
  TEST_ASSERT_EQUAL_UINT16(5, g_pl.tracks());
  expectRec(g_pl, 0, "/", 0, 0, 1);
  expectRec(g_pl, 1, "A", 1, 1, 1);
  expectRec(g_pl, 2, "B", 2, 2, 1);
  expectRec(g_pl, 3, "C", 3, 3, 2);
  checkTree(g_pl);
  char p[64];
  TEST_ASSERT_TRUE(g_pl.folderPath(3, p, sizeof p));
  TEST_ASSERT_EQUAL_STRING("/A/B/C", p);
}

// ---- 2. Проміжні папки без файлів (count = 0, from = наступний трек) ----
void test_intermediate_folders_without_files() {
  Walk w;
  w.begin();
  w.down("A");        // без треків
  w.down("B");        // без треків
  w.down("C");
  TEST_ASSERT_TRUE(w.file("c1"));
  w.up();
  w.down("D");
  TEST_ASSERT_TRUE(w.file("d1"));
  w.up(); w.up(); w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(5, g_pl.folders());
  expectRec(g_pl, 0, "/", 0, 0, 0);  // корінь без власних треків, але з нащадками
  expectRec(g_pl, 1, "A", 1, 0, 0);
  expectRec(g_pl, 2, "B", 2, 0, 0);
  expectRec(g_pl, 3, "C", 3, 0, 1);
  expectRec(g_pl, 4, "D", 3, 1, 1);
  TEST_ASSERT_EQUAL_INT(2, g_pl.folderParent(3));
  TEST_ASSERT_EQUAL_INT(2, g_pl.folderParent(4));  // D — брат C: той самий батько B
  checkTree(g_pl);
}

// ---- 3. Гілка без жодного файлу пропущена (на початку, всередині й наприкінці) ----
void test_branch_without_files_is_skipped() {
  Walk w;
  w.begin();
  TEST_ASSERT_TRUE(w.file("r1"));
  w.down("E1"); w.down("E2"); w.down("E3"); w.up(); w.up(); w.up();  // порожня гілка
  w.down("A");
  w.down("Empty"); w.up();
  w.down("B");
  TEST_ASSERT_TRUE(w.file("b1"));
  w.up(); w.up();
  w.down("Z"); w.down("Z2"); w.up(); w.up();  // порожня гілка наприкінці
  w.end();
  TEST_ASSERT_EQUAL_UINT16(3, g_pl.folders());  // «/», A, B
  expectRec(g_pl, 0, "/", 0, 0, 1);
  expectRec(g_pl, 1, "A", 1, 1, 0);
  expectRec(g_pl, 2, "B", 2, 1, 1);
  checkTree(g_pl);
}

// ---- 4. Однакові імена («New») у різних гілках ----
void test_same_names_in_different_branches() {
  Walk w;
  w.begin();
  w.down("X");
  w.down("New");
  TEST_ASSERT_TRUE(w.file("a"));
  w.down("New");  // «New» усередині «New»
  TEST_ASSERT_TRUE(w.file("b"));
  w.up(); w.up(); w.up();
  w.down("Y");
  w.down("New");
  TEST_ASSERT_TRUE(w.file("c"));
  w.up(); w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(6, g_pl.folders());  // «/», X, New, New, Y, New
  expectRec(g_pl, 2, "New", 2, 0, 1);
  expectRec(g_pl, 3, "New", 3, 1, 1);
  expectRec(g_pl, 5, "New", 2, 2, 1);
  TEST_ASSERT_EQUAL_INT(1, g_pl.folderParent(2));  // X
  TEST_ASSERT_EQUAL_INT(2, g_pl.folderParent(3));  // перший New
  TEST_ASSERT_EQUAL_INT(4, g_pl.folderParent(5));  // Y
  checkTree(g_pl);
  char p[64];
  TEST_ASSERT_TRUE(g_pl.folderPath(3, p, sizeof p));
  TEST_ASSERT_EQUAL_STRING("/X/New/New", p);
  TEST_ASSERT_TRUE(g_pl.folderPath(5, p, sizeof p));
  TEST_ASSERT_EQUAL_STRING("/Y/New", p);
  TEST_ASSERT_EQUAL_UINT16(0, g_pl.indexOfPath("/X/New/a.mp3"));
  TEST_ASSERT_EQUAL_UINT16(1, g_pl.indexOfPath("/X/New/New/b.mp3"));
  TEST_ASSERT_EQUAL_UINT16(2, g_pl.indexOfPath("/Y/New/c.mp3"));
  TEST_ASSERT_EQUAL_UINT16(Playlist::kNone, g_pl.indexOfPath("/Y/New/a.mp3"));
}

// ---- 5. Корінь без прямих файлів ----
void test_root_without_direct_files() {
  Walk w;
  w.begin();
  w.down("A");
  TEST_ASSERT_TRUE(w.file("a1"));
  w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(2, g_pl.folders());
  expectRec(g_pl, 0, "/", 0, 0, 0);
  expectRec(g_pl, 1, "A", 1, 0, 1);
  checkTree(g_pl);
}

// ---- 5б. Зовсім без файлів: порожня таблиця ----
void test_no_files_means_no_folders() {
  Walk w;
  w.begin();
  w.down("A"); w.down("B"); w.up(); w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(0, g_pl.folders());
  TEST_ASSERT_EQUAL_UINT16(0, g_pl.tracks());
}

// ---- 6. Глибина 17 → затиснення до 15 (стек предків 16 елементів) ----
void test_depth_17_clamped_to_15() {
  static_assert(FolderTree<Playlist>::kStack == 16, "стек предків ≤ 16");
  static_assert(FolderTree<Playlist>::kMaxDepth == 15, "максимум 15");
  Walk w;
  w.begin();
  char nm[8];
  for (int d = 1; d <= 17; d++) {
    snprintf(nm, sizeof nm, "d%d", d);
    w.down(nm);
    if (d >= 15) TEST_ASSERT_TRUE(w.file(d == 15 ? "x" : d == 16 ? "y" : "z"));
  }
  TEST_ASSERT_EQUAL_UINT(17, w.t.depth());
  for (int d = 17; d >= 1; d--) w.up();
  // після повернення — сусідня гілка біля d1
  w.down("d1b");
  TEST_ASSERT_TRUE(w.file("o"));
  w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(17, g_pl.folders());  // «/», d1..d15, d1b (d16 і d17 окремих записів не мають)
  for (int d = 0; d <= 15; d++) TEST_ASSERT_EQUAL_UINT8(d, g_pl.folderDepth(d));
  expectRec(g_pl, 15, "d15", 15, 0, 3);  // треки x, y, z — один суцільний діапазон
  expectRec(g_pl, 16, "d1b", 1, 3, 1);   // «/d1b» у корені: після повернення зі стеку 17 рівнів нова гілка реєструється коректно
  TEST_ASSERT_EQUAL_INT(0, g_pl.folderParent(16));
  checkTree(g_pl);
}

// ---- 7. Переповнення таблиці/арени → false, узгоджений префікс, без хвоста порожніх записів ----
void fillRoot(Walk& w, size_t leaveFree) {
  char big[110];
  memset(big, 'x', sizeof big - 1);
  big[sizeof big - 1] = 0;
  int guard = 0;
  while (Playlist::capacity() - g_pl.used() > leaveFree && guard++ < 1000) {
    big[0] = (char)('a' + guard % 26);
    TEST_ASSERT_TRUE(w.file(big));
  }
}

void test_overflow_in_track_keeps_consistent_prefix() {
  Walk w;
  w.begin();
  char big[250];
  memset(big, 'k', sizeof big - 1);
  big[sizeof big - 1] = 0;
  bool failed = false;
  for (int i = 0; i < 200 && !failed; i++) failed = !w.file(big);
  TEST_ASSERT_TRUE(failed);
  w.end();
  TEST_ASSERT_TRUE(g_pl.tracks() > 10);
  TEST_ASSERT_EQUAL_UINT16(1, g_pl.folders());
  checkTree(g_pl);
}

void test_overflow_in_ancestors_trims_empty_tail() {
  Walk w;
  w.begin();
  fillRoot(w, 150);  // лишилось менше 150 Б: A+B+C (3 × 49 Б) і трек уже не влізуть
  const uint16_t before = g_pl.tracks();
  const size_t usedBefore = g_pl.used();
  char a[64], b[64], c[64];
  memset(a, 'A', 40); a[40] = 0;
  memset(b, 'B', 40); b[40] = 0;
  memset(c, 'C', 40); c[40] = 0;
  w.down(a); w.down(b); w.down(c);
  TEST_ASSERT_FALSE(w.file("t"));  // переповнення: хтось із A/B/C (або трек) не влізли
  w.end();
  TEST_ASSERT_EQUAL_UINT16(before, g_pl.tracks());  // трек не доданий
  TEST_ASSERT_EQUAL_UINT16(1, g_pl.folders());      // хвіст порожніх записів (A, B, C — скільки встигли) відкинуто
  TEST_ASSERT_EQUAL_UINT32(usedBefore, g_pl.used());  // памʼять імен відкинутих папок повернена в пул
  checkTree(g_pl);
}

void test_trim_keeps_intermediate_with_descendants() {
  g_pl.clear();
  TEST_ASSERT_EQUAL_INT(0, g_pl.addFolder(Playlist::kNone, "/", 1));
  TEST_ASSERT_EQUAL_INT(1, g_pl.addFolder(0, "A", 1));  // проміжна
  TEST_ASSERT_EQUAL_INT(2, g_pl.addFolder(1, "B", 1));
  TEST_ASSERT_TRUE(g_pl.addTrack("t", 1));
  TEST_ASSERT_EQUAL_INT(3, g_pl.addFolder(0, "E", 1));  // порожній хвіст
  g_pl.trimEmptyTail();
  TEST_ASSERT_EQUAL_UINT16(3, g_pl.folders());
  checkTree(g_pl);
  g_pl.clear();
  TEST_ASSERT_EQUAL_INT(0, g_pl.addFolder(Playlist::kNone, "/", 1));
  g_pl.trimEmptyTail();
  TEST_ASSERT_EQUAL_UINT16(0, g_pl.folders());
}

// ---- 8. Pre-order і інваріант «батько = найближчий попередній із d-1» на складному дереві ----
void test_preorder_complex_tree() {
  Walk w;
  w.begin();
  TEST_ASSERT_TRUE(w.file("r"));
  w.down("A");
  w.down("B"); TEST_ASSERT_TRUE(w.file("b")); w.up();
  w.down("C"); TEST_ASSERT_TRUE(w.file("c1")); TEST_ASSERT_TRUE(w.file("c2"));
  w.down("C2"); w.down("C3"); TEST_ASSERT_TRUE(w.file("c3")); w.up(); w.up();
  w.up();
  w.up();
  w.down("D");
  w.down("E");
  w.down("F"); TEST_ASSERT_TRUE(w.file("f")); w.up();
  w.up(); w.up();
  w.end();
  // «/», A(0), B, C, C2(0), C3, D(0), E(0), F
  TEST_ASSERT_EQUAL_UINT16(9, g_pl.folders());
  TEST_ASSERT_EQUAL_UINT16(6, g_pl.tracks());
  const uint8_t dep[9] = {0, 1, 2, 2, 3, 4, 1, 2, 3};
  for (int i = 0; i < 9; i++) TEST_ASSERT_EQUAL_UINT8(dep[i], g_pl.folderDepth(i));
  checkTree(g_pl);
}

// ---- 9. Σ count = кількість треків, діапазони суцільні — на великому дереві; і пакування parent/depth у запис ----
void test_many_folders_pack_parent_index_and_depth() {
  g_pl.clear();
  TEST_ASSERT_EQUAL_INT(0, g_pl.addFolder(Playlist::kNone, "/", 1));
  for (int i = 1; i <= 1200; i++) TEST_ASSERT_EQUAL_INT(i, g_pl.addFolder(0, "n", 1));
  const int c = g_pl.addFolder(1100, "c", 1);  // батько з індексом > 255 і > 1024
  TEST_ASSERT_EQUAL_INT(1201, c);
  TEST_ASSERT_EQUAL_INT(1100, g_pl.folderParent(c));
  TEST_ASSERT_EQUAL_UINT8(2, g_pl.folderDepth(c));
  TEST_ASSERT_EQUAL_UINT8(1, g_pl.folderDepth(1100));
  // ланцюжок до межі глибини й за нею
  int prev = 0;
  for (int d = 1; d <= 20; d++) {
    prev = g_pl.addFolder((uint16_t)prev, "z", 1);
    if (prev < 0) break;
    TEST_ASSERT_EQUAL_UINT8(d < 15 ? d : 15, g_pl.folderDepth(prev));
  }
  char p[32];
  TEST_ASSERT_TRUE(g_pl.folderPath(c, p, sizeof p));
  TEST_ASSERT_EQUAL_STRING("/n/c", p);
}

void test_sum_counts_and_contiguity_many_tracks() {
  Walk w;
  w.begin();
  char nm[16];
  for (int a = 0; a < 20; a++) {
    snprintf(nm, sizeof nm, "A%d", a);
    w.down(nm);
    if (a % 3 == 0) {  // кожна третя — без власних файлів
      for (int b = 0; b < 4; b++) {
        snprintf(nm, sizeof nm, "B%d", b);
        w.down(nm);
        for (int t = 0; t < b; t++) TEST_ASSERT_TRUE(w.file("t"));  // b = 0 → гілка без файлів
        w.up();
      }
    } else {
      for (int t = 0; t < 5; t++) TEST_ASSERT_TRUE(w.file("t"));
    }
    w.up();
  }
  w.end();
  checkTree(g_pl);
  TEST_ASSERT_TRUE(g_pl.tracks() > 50);
}

// ---- 10. M12b (v6): FLIST бачить корінь і проміжні папки (count = 0) + папки з треками, у тому ж порядку pre-order ----
void test_flist_adapter_v6() {
  Walk w;
  w.begin();
  w.down("A"); w.down("B");
  TEST_ASSERT_TRUE(w.file("b1"));
  w.up();
  w.down("C");
  TEST_ASSERT_TRUE(w.file("c1"));
  TEST_ASSERT_TRUE(w.file("c2"));
  w.up(); w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(4, g_pl.folders());  // «/», A, B, C — внутрішня таблиця
  PlaylistLists::Folders fo(g_pl);
  TEST_ASSERT_EQUAL_UINT16(4, fo.count());       // назовні: корінь і A (проміжні, count 0), B і C
  static const struct { const char* nm; uint8_t depth; uint16_t first, cnt; } kExp[4] = {
      {"/", 0, 1, 0}, {"A", 1, 1, 0}, {"B", 2, 1, 1}, {"C", 2, 2, 2}};
  for (uint16_t k = 1; k <= 4; k++) {
    uint8_t dp = 99;
    uint16_t first, cnt;
    char nm[16];
    TEST_ASSERT_TRUE(fo.folder(k, dp, first, cnt, nm, sizeof nm));
    TEST_ASSERT_EQUAL_STRING(kExp[k - 1].nm, nm);
    TEST_ASSERT_EQUAL_UINT8(kExp[k - 1].depth, dp);
    TEST_ASSERT_EQUAL_UINT16(kExp[k - 1].first, first);
    TEST_ASSERT_EQUAL_UINT16(kExp[k - 1].cnt, cnt);
  }
}

// ---- Інтеграція: справжній Scanner на фейковому носії ----
struct FEnt {
  const char* dir;  // каталог-власник: "" = корінь, "/A", "/A/B"
  const char* name;
  bool isDir;
  bool hidden;
};

class FakeMedia : public IMedia {
 public:
  const FEnt* ents = nullptr;
  int nEnts = 0;
  int genFiles = 0;  // > 0: корінь починається з genFiles згенерованих довгих mp3 (для переповнення), далі звичайні записи ents
  bool begin() override { return true; }
  MediaEvent poll(uint32_t) override { return MediaEvent::None; }
  bool mount() override { return true; }
  void unmount() override {}
  bool mounted() const override { return true; }
  bool present() const override { return true; }
  int openDir(const char* path) override {
    char dir[320];
    if (!strcmp(path, "/")) dir[0] = 0;
    else strncpy(dir, path, sizeof dir - 1), dir[sizeof dir - 1] = 0;
    if (dir[0] && !dirExists(dir)) return -1;
    for (int h = 0; h < 8; h++)
      if (!used_[h]) {
        used_[h] = true;
        idx_[h] = 0;
        gidx_[h] = 0;
        strcpy(dir_[h], dir);
        return h;
      }
    return -1;
  }
  int nextEntry(int h, MediaEntry& e) override {
    if (genFiles && !dir_[h][0] && gidx_[h] < genFiles) {
      memset(&e, 0, sizeof e);
      memset(e.name, 'g', 200);
      snprintf(e.name, 8, "%05d", gidx_[h]);
      e.name[5] = 'g';
      strcpy(e.name + 200, ".mp3");  // стем 200 Б → 203 Б арени на трек
      e.nameOk = true;
      gidx_[h]++;
      return 1;
    }
    while (idx_[h] < nEnts) {
      const FEnt& x = ents[idx_[h]++];
      if (strcmp(x.dir, dir_[h]) != 0) continue;
      memset(&e, 0, sizeof e);
      strcpy(e.name, x.name);
      e.nameOk = true;
      e.isDir = x.isDir;
      e.hidden = x.hidden;
      return 1;
    }
    return 0;
  }
  void closeDir(int h) override { used_[h] = false; }
  IFileReader& reader() override { return *reinterpret_cast<IFileReader*>(dummy_); }  // у цих тестах не викликається
  void info(MediaInfo&) override {}
  int openCount() const {
    int n = 0;
    for (int h = 0; h < 8; h++) n += used_[h];
    return n;
  }

 private:
  bool dirExists(const char* path) const {
    for (int i = 0; i < nEnts; i++) {
      if (!ents[i].isDir) continue;
      char full[640];
      snprintf(full, sizeof full, "%s/%s", ents[i].dir, ents[i].name);
      if (!strcmp(full, path)) return true;
    }
    return false;
  }
  bool used_[8] = {};
  int idx_[8] = {};
  int gidx_[8] = {};
  char dir_[8][320] = {};
  alignas(8) char dummy_[64] = {};
};

Scanner::St runScan(Scanner& sc, FakeMedia& m) {
  sc.start(m, g_pl);
  int guard = 0;
  while (sc.state() == Scanner::St::Running && guard++ < 100000) sc.step(50);
  return sc.state();
}

// ---- M12b: глибини 0…7 у FLIST, проміжні папки, однакові імена в різних гілках, довгі шляхи ----
// Перевірка видачі FLIST: pre-order, depth з Playlist, батько = найближчий попередній із depth−1, from проміжної = from наступного запису.
void checkFlistRecords(const Playlist& pl) {
  PlaylistLists::Folders fo(pl);
  const uint16_t F = fo.count();
  TEST_ASSERT_TRUE(ListCodec::foldersConsistent(fo, F, pl.tracks()));
  uint16_t prevFirst = 0;
  for (uint16_t k = 1; k <= F; k++) {
    uint8_t dp;
    uint16_t first, cnt;
    char nm[64];
    TEST_ASSERT_TRUE(fo.folder(k, dp, first, cnt, nm, sizeof nm));
    TEST_ASSERT_TRUE(first >= prevFirst);  // from не спадає
    prevFirst = first;
    if (k == 1) { TEST_ASSERT_EQUAL_UINT8(0, dp); TEST_ASSERT_EQUAL_STRING("/", nm); }
  }
}

void test_flist_v6_depth_0_to_7_with_files_at_every_level() {
  Walk w;
  w.begin();
  TEST_ASSERT_TRUE(w.file("r"));
  char nm[8];
  for (int d = 1; d <= 7; d++) {
    snprintf(nm, sizeof nm, "L%d", d);
    w.down(nm);
    TEST_ASSERT_TRUE(w.file("t"));
  }
  for (int d = 7; d >= 1; d--) w.up();
  w.end();
  TEST_ASSERT_EQUAL_UINT16(8, g_pl.folders());
  PlaylistLists::Folders fo(g_pl);
  TEST_ASSERT_EQUAL_UINT16(8, fo.count());
  for (uint16_t k = 1; k <= 8; k++) {
    uint8_t dp = 99;
    uint16_t first, cnt;
    char n2[16];
    TEST_ASSERT_TRUE(fo.folder(k, dp, first, cnt, n2, sizeof n2));
    TEST_ASSERT_EQUAL_UINT8(k - 1, dp);  // depth 0…7
    TEST_ASSERT_EQUAL_UINT16(k, first);
    TEST_ASSERT_EQUAL_UINT16(1, cnt);
  }
  checkFlistRecords(g_pl);
}

void test_flist_v6_depth_7_only_deepest_has_file_all_intermediate() {
  Walk w;
  w.begin();
  char nm[8];
  for (int d = 1; d <= 7; d++) {
    snprintf(nm, sizeof nm, "L%d", d);
    w.down(nm);
  }
  TEST_ASSERT_TRUE(w.file("deep"));
  for (int d = 7; d >= 1; d--) w.up();
  w.end();
  PlaylistLists::Folders fo(g_pl);
  TEST_ASSERT_EQUAL_UINT16(8, fo.count());  // корінь + 6 проміжних + лист
  for (uint16_t k = 1; k <= 8; k++) {
    uint8_t dp = 99;
    uint16_t first, cnt;
    char n2[16];
    TEST_ASSERT_TRUE(fo.folder(k, dp, first, cnt, n2, sizeof n2));
    TEST_ASSERT_EQUAL_UINT8(k - 1, dp);
    TEST_ASSERT_EQUAL_UINT16(1, first);               // усі from = 1 (єдиний трек)
    TEST_ASSERT_EQUAL_UINT16(k == 8 ? 1 : 0, cnt);    // count = 0 у всіх, крім листа
  }
  checkFlistRecords(g_pl);
  char path[64];
  TEST_ASSERT_TRUE(g_pl.trackPath(0, path, sizeof path));
  TEST_ASSERT_EQUAL_STRING("/L1/L2/L3/L4/L5/L6/L7/deep.mp3", path);
}

// Носій власника: Музика/Класика/Бах, Музика/Рок, дві «Нова папка» в різних гілках; корінь без файлів.
void test_flist_v6_owner_layout_same_names_in_different_branches() {
  Walk w;
  w.begin();
  w.down("Музика");
  w.down("Класика"); w.down("Бах");
  TEST_ASSERT_TRUE(w.file("p1")); TEST_ASSERT_TRUE(w.file("p2"));
  w.up(); w.up();
  w.down("Рок");
  TEST_ASSERT_TRUE(w.file("r1"));
  w.up();
  w.down("Нова папка");
  TEST_ASSERT_TRUE(w.file("n1"));
  w.up(); w.up();
  w.down("Інше");
  w.down("Нова папка");
  TEST_ASSERT_TRUE(w.file("n1"));  // те саме імʼя файлу в іншій гілці
  w.up(); w.up();
  w.end();
  PlaylistLists::Folders fo(g_pl);
  static const struct { const char* nm; uint8_t d; uint16_t first, cnt; } kExp[] = {
      {"/", 0, 1, 0}, {"Музика", 1, 1, 0}, {"Класика", 2, 1, 0}, {"Бах", 3, 1, 2},
      {"Рок", 2, 3, 1}, {"Нова папка", 2, 4, 1}, {"Інше", 1, 5, 0}, {"Нова папка", 2, 5, 1}};
  TEST_ASSERT_EQUAL_UINT16(8, fo.count());
  for (uint16_t k = 1; k <= 8; k++) {
    uint8_t dp;
    uint16_t first, cnt;
    char n2[64];
    TEST_ASSERT_TRUE(fo.folder(k, dp, first, cnt, n2, sizeof n2));
    TEST_ASSERT_EQUAL_STRING(kExp[k - 1].nm, n2);
    TEST_ASSERT_EQUAL_UINT8(kExp[k - 1].d, dp);
    TEST_ASSERT_EQUAL_UINT16(kExp[k - 1].first, first);
    TEST_ASSERT_EQUAL_UINT16(kExp[k - 1].cnt, cnt);
  }
  checkFlistRecords(g_pl);
  // однакові імена файлів у двох «Нова папка» → різні треки, шлях → індекс однозначний (PLAYFILE/резюме)
  TEST_ASSERT_EQUAL_UINT16(3, g_pl.indexOfPath("/Музика/Нова папка/n1.mp3"));
  TEST_ASSERT_EQUAL_UINT16(4, g_pl.indexOfPath("/Інше/Нова папка/n1.mp3"));
}

// Довгий шлях: каталог, шлях якого ≥ kScanPathMax (256), пропускається (longName), без краху; решта дерева на місці.
void test_scanner_long_path_dir_skipped_not_crash() {
  static char n100[101];
  memset(n100, 'q', 100);
  n100[100] = 0;
  static char p1[200], p2[300], p3[400];
  snprintf(p1, sizeof p1, "/%s", n100);                    // рівень 1: шлях 101
  snprintf(p2, sizeof p2, "/%s/%s", n100, n100);           // рівень 2: шлях 202
  snprintf(p3, sizeof p3, "/%s/%s/%s", n100, n100, n100);  // рівень 3: шлях 303 ≥ 256
  static FEnt ents[8];
  ents[0] = FEnt{"", n100, true, false};
  ents[1] = FEnt{p1, n100, true, false};
  ents[2] = FEnt{p2, n100, true, false};        // шлях 303 ≥ kScanPathMax: не відкривається (longName)
  ents[3] = FEnt{p3, "lost.mp3", false, false};
  ents[4] = FEnt{p2, "ok2.mp3", false, false};  // рівень 2 (шлях 202) — лишається
  ents[5] = FEnt{"", "r.mp3", false, false};
  FakeMedia m;
  m.ents = ents;
  m.nEnts = 6;
  Scanner sc;
  TEST_ASSERT_TRUE(runScan(sc, m) == Scanner::St::Done);
  TEST_ASSERT_EQUAL_INT(0, m.openCount());
  TEST_ASSERT_TRUE(sc.stats().longName >= 1);
  TEST_ASSERT_EQUAL_UINT16(2, g_pl.tracks());  // r.mp3 і ok2.mp3; lost.mp3 у пропущеному каталозі не прочитано
  checkTree(g_pl);
  checkFlistRecords(g_pl);
}

// Власник: каталог глибше kScanMaxDepth ігнорується (deepDirs), його треки в список не потрапляють, решта цілісна
void test_scanner_owner_layout_depth5_and_deeper_ignored() {
  static const FEnt kEnts[] = {
      {"", "Музика", true, false},
      {"/Музика", "Класика", true, false},
      {"/Музика/Класика", "Бах", true, false},
      {"/Музика/Класика/Бах", "Глибше", true, false},   // рівень 4: сканується (kScanMaxDepth = 5)
      {"/Музика/Класика/Бах/Глибше", "Ще", true, false},  // рівень 5: сканується
      {"/Музика/Класика/Бах/Глибше/Ще", "y.mp3", false, false},
      {"/Музика/Класика/Бах/Глибше/Ще", "Забагато", true, false},  // рівень 6 > kScanMaxDepth: ігнорується
      {"/Музика/Класика/Бах/Глибше/Ще/Забагато", "z.mp3", false, false},
      {"/Музика/Класика/Бах", "b1.mp3", false, false},
      {"/Музика", "Рок", true, false},
      {"/Музика/Рок", "r1.mp3", false, false},
      {"/Музика", "Нова папка", true, false},
      {"/Музика/Нова папка", "n.mp3", false, false},
      {"", "Інше", true, false},
      {"/Інше", "Нова папка", true, false},
      {"/Інше/Нова папка", "n.mp3", false, false},
  };
  FakeMedia m;
  m.ents = kEnts;
  m.nEnts = (int)(sizeof kEnts / sizeof kEnts[0]);
  Scanner sc;
  TEST_ASSERT_TRUE(runScan(sc, m) == Scanner::St::Done);
  TEST_ASSERT_EQUAL_UINT16(5, g_pl.tracks());  // b1, y, r1, n, n; z.mp3 (рівень 6) не потрапив
  TEST_ASSERT_TRUE(sc.stats().deepDirs >= 1);
  PlaylistLists::Folders fo(g_pl);
  TEST_ASSERT_EQUAL_UINT16(10, fo.count());  // /, Музика, Класика, Бах, Глибше, Ще, Рок, Нова папка, Інше, Нова папка
  checkFlistRecords(g_pl);
}

void test_scanner_builds_tree_with_depth() {
  static const FEnt kEnts[] = {
      {"", "Empty", true, false},        // каталог раніше за файли: файли все одно йдуть першими
      {"/Empty", "Empty2", true, false},
      {"", "A", true, false},
      {"/A", "B", true, false},
      {"/A/B", "b1.mp3", false, false},
      {"/A/B", "b2.MP3", false, false},
      {"", "r1.mp3", false, false},
      {"", "readme.txt", false, false},
      {"", ".hid.mp3", false, false},
      {"", "C", true, false},
      {"/C", "D", true, false},
      {"/C/D", "E", true, false},
      {"/C/D/E", "F", true, false},
      {"/C/D/E/F", "G", true, false},    // рівень 5 = kScanMaxDepth: сканується
      {"/C/D/E/F/G", "g1.mp3", false, false},
      {"/C/D/E/F/G", "H", true, false},  // рівень 6 > kScanMaxDepth (5): ігнорується
      {"/C/D/E/F/G/H", "deep.mp3", false, false},
      {"/C", "c1.mp3", false, false},
  };
  FakeMedia m;
  m.ents = kEnts;
  m.nEnts = (int)(sizeof kEnts / sizeof kEnts[0]);
  Scanner sc;
  TEST_ASSERT_TRUE(runScan(sc, m) == Scanner::St::Done);
  TEST_ASSERT_EQUAL_INT(0, m.openCount());  // усі каталоги закрито
  TEST_ASSERT_EQUAL_UINT16(5, g_pl.tracks());  // r1, b1, b2, c1, g1
  TEST_ASSERT_EQUAL_UINT16(8, g_pl.folders()); // «/», A, B, C, D, E, F, G: Empty без треків пропущено; H (рівень 6) не скануємо
  expectRec(g_pl, 0, "/", 0, 0, 1);
  expectRec(g_pl, 1, "A", 1, 1, 0);
  expectRec(g_pl, 2, "B", 2, 1, 2);
  expectRec(g_pl, 3, "C", 1, 3, 1);
  expectRec(g_pl, 4, "D", 2, 4, 0);
  expectRec(g_pl, 5, "E", 3, 4, 0);
  expectRec(g_pl, 6, "F", 4, 4, 0);
  expectRec(g_pl, 7, "G", 5, 4, 1);
  checkTree(g_pl);
  TEST_ASSERT_EQUAL_UINT16(4, sc.stats().foldersWithTracks);
  TEST_ASSERT_EQUAL_UINT16(8, sc.stats().foldersTotal);
  TEST_ASSERT_TRUE(sc.stats().deepDirs >= 1);
  // повторний скан того ж носія дає ту саму таблицю (стан Scanner/FolderTree скинуто)
  TEST_ASSERT_TRUE(runScan(sc, m) == Scanner::St::Done);
  TEST_ASSERT_EQUAL_UINT16(8, g_pl.folders());
  checkTree(g_pl);
}

void test_scanner_overflow_prefix_consistent() {
  FakeMedia m;
  m.genFiles = 120;  // 120 × 205 Б > 16 КБ
  Scanner sc;
  TEST_ASSERT_TRUE(runScan(sc, m) == Scanner::St::Overflow);
  TEST_ASSERT_TRUE(sc.stats().overflow);
  TEST_ASSERT_EQUAL_INT(0, m.openCount());
  TEST_ASSERT_TRUE(g_pl.tracks() > 50 && g_pl.tracks() < 120);
  TEST_ASSERT_EQUAL_UINT16(1, g_pl.folders());
  checkTree(g_pl);
}

// Переповнення в підкаталозі: папку «S» зареєстровано (10 Б влізло), а трек (249 Б) — ні; після скану порожнього хвоста немає
void test_scanner_overflow_in_subdir_trims_empty_folder() {
  static char longMp3[260];
  memset(longMp3, 'y', 246);
  strcpy(longMp3 + 246, ".mp3");  // стем 246 Б
  const FEnt ents[] = {{"", "S", true, false}, {"/S", longMp3, false, false}};
  FakeMedia m;
  m.genFiles = 80;  // 80 × 203 Б + запис кореня: лишається 134 Б
  m.ents = ents;
  m.nEnts = 2;
  Scanner sc;
  TEST_ASSERT_TRUE(runScan(sc, m) == Scanner::St::Overflow);
  TEST_ASSERT_EQUAL_UINT16(80, g_pl.tracks());
  TEST_ASSERT_EQUAL_UINT16(1, g_pl.folders());  // «S» без треків відкинуто
  TEST_ASSERT_EQUAL_UINT16(1, sc.stats().foldersTotal);
  TEST_ASSERT_EQUAL_UINT16(1, sc.stats().foldersWithTracks);
  checkTree(g_pl);
}

// Порушення порядку «файли до підкаталогів» (не буває в Scanner) не розриває діапазон: трек відхиляється
void test_late_file_after_subdir_is_rejected() {
  Walk w;
  w.begin();
  TEST_ASSERT_TRUE(w.file("r1"));
  w.down("A");
  TEST_ASSERT_TRUE(w.file("a1"));
  w.up();
  TEST_ASSERT_FALSE(w.file("late"));  // останній запис — «A», а не корінь
  w.end();
  TEST_ASSERT_EQUAL_UINT16(2, g_pl.tracks());
  checkTree(g_pl);
}

}  // namespace

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_nested_three_levels);
  RUN_TEST(test_intermediate_folders_without_files);
  RUN_TEST(test_branch_without_files_is_skipped);
  RUN_TEST(test_same_names_in_different_branches);
  RUN_TEST(test_root_without_direct_files);
  RUN_TEST(test_no_files_means_no_folders);
  RUN_TEST(test_depth_17_clamped_to_15);
  RUN_TEST(test_overflow_in_track_keeps_consistent_prefix);
  RUN_TEST(test_overflow_in_ancestors_trims_empty_tail);
  RUN_TEST(test_trim_keeps_intermediate_with_descendants);
  RUN_TEST(test_preorder_complex_tree);
  RUN_TEST(test_many_folders_pack_parent_index_and_depth);
  RUN_TEST(test_sum_counts_and_contiguity_many_tracks);
  RUN_TEST(test_flist_adapter_v6);
  RUN_TEST(test_flist_v6_depth_0_to_7_with_files_at_every_level);
  RUN_TEST(test_flist_v6_depth_7_only_deepest_has_file_all_intermediate);
  RUN_TEST(test_flist_v6_owner_layout_same_names_in_different_branches);
  RUN_TEST(test_scanner_long_path_dir_skipped_not_crash);
  RUN_TEST(test_scanner_owner_layout_depth5_and_deeper_ignored);
  RUN_TEST(test_scanner_builds_tree_with_depth);
  RUN_TEST(test_scanner_overflow_prefix_consistent);
  RUN_TEST(test_scanner_overflow_in_subdir_trims_empty_folder);
  RUN_TEST(test_late_file_after_subdir_is_rejected);
  return UNITY_END();
}

