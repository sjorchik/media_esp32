// M11c2a: адаптери Playlist → list_codec, збирання кадрів LIST/FLIST/LISTID, ListHub (стани, діапазони, власник списку, лічильник id),
// порядок повного стану. Справжній Playlist (арена), без носія й без FreeRTOS. Не покривається на хості: див. hwcheck_M11c2a.md, розд. «що не на хості».
//
// Playlist лінкується так само, як у наявних наборах (native env). Якщо лінкер скаржиться на Playlist::addFolder — збірка native не
// включає src/media/playlist.cpp: додайте його до build_src_filter native або скомпілюйте набір з -DM11C2A_INCLUDE_PLAYLIST_CPP=1.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unity.h>

#include "media/playlist.h"
#include "media/playlist_lists.h"
#include "proto/frame.h"
#include "proto/list_codec.h"
#include "proto/list_page.h"
#include "sources/list_hub.h"
#if defined(M11C2A_INCLUDE_PLAYLIST_CPP)
#include "../../src/media/playlist.cpp"
#endif
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <initializer_list>
#include <new>

// ---- лічильник виділень (лише цей набір): жодних new/malloc під час LIST/FLIST/LISTID ----
static volatile unsigned s_newCalls = 0;
void* operator new(size_t n) { s_newCalls = s_newCalls + 1; void* p = malloc(n ? n : 1); if (!p) abort(); return p; }
void* operator new[](size_t n) { s_newCalls = s_newCalls + 1; void* p = malloc(n ? n : 1); if (!p) abort(); return p; }
void operator delete(void* p) noexcept { free(p); }
void operator delete[](void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
void operator delete[](void* p, size_t) noexcept { free(p); }

void setUp(void) {}
void tearDown(void) {}

namespace {

using ListCodec::Op;
using ListCodec::Verdict;

// ---------- побудова Playlist так, як це робить Scanner (корінь, файли, підкаталоги; предки реєструються при першому треку) ----------
struct Fx {
  Playlist pl;
  Fx() { pl.clear(); }
  int folder(int parent, const char* nm) { return pl.addFolder(parent < 0 ? Playlist::kNone : (uint16_t)parent, nm, strlen(nm)); }
  void track(const char* nm) { TEST_ASSERT_TRUE_MESSAGE(pl.addTrack(nm, strlen(nm)), "арена переповнена в тесті"); }
  void tracks(int n, const char* prefix) {
    char b[48];
    for (int i = 1; i <= n; i++) { snprintf(b, sizeof b, "%s%d", prefix, i); track(b); }
  }
};

// Кадр → поля. Перевіряє $…*XX\n, довжину ≤255 і суму.
struct Frame {
  char body[260];
  size_t len;
};
bool parseFrame(const char* f, size_t n, Frame& o) {
  if (n < 6 || n > 255 || f[0] != '$' || f[n - 1] != '\n' || f[n - 4] != '*') return false;
  o.len = n - 5;
  memcpy(o.body, f + 1, o.len);
  o.body[o.len] = 0;
  char hex[3] = {f[n - 3], f[n - 2], 0};
  return (uint8_t)strtoul(hex, nullptr, 16) == proto::xorSum(o.body, o.len);
}
void pctDecode(char* s) {
  char* w = s;
  for (const char* r = s; *r;) {
    if (*r == '%' && r[1] && r[2]) { char h[3] = {r[1], r[2], 0}; *w++ = (char)strtoul(h, nullptr, 16); r += 3; }
    else *w++ = *r++;
  }
  *w = 0;
}
// Поділ BODY по комах (імена екрановані, тож кома — завжди роздільник)
int splitComma(char* b, char** out, int max) {
  int n = 0;
  out[n++] = b;
  for (char* p = b; *p && n < max; p++) if (*p == ',') { *p = 0; out[n++] = p + 1; }
  return n;
}
bool validUtf8(const char* s) {
  const uint8_t* p = (const uint8_t*)s;
  while (*p) {
    int n = *p < 0x80 ? 1 : (*p >= 0xC2 && *p < 0xE0) ? 2 : (*p >= 0xE0 && *p < 0xF0) ? 3 : (*p >= 0xF0 && *p < 0xF5) ? 4 : 0;
    if (!n) return false;
    for (int k = 1; k < n; k++) if ((p[k] & 0xC0) != 0x80) return false;
    p += n;
  }
  return true;
}
bool parseU(const char* s, uint32_t& v) {  // строгий беззнаковий десятковий (як proto::parseUInt, без провідних нулів у тестових значеннях)
  if (!s || !*s) return false;
  v = 0;
  for (; *s; s++) { if (*s < '0' || *s > '9') return false; v = v * 10 + (uint32_t)(*s - '0'); if (v > 100000) return false; }
  return true;
}

// ================================================================ адаптери
void test_names_one_based_and_bounds() {
  Fx x;
  x.folder(-1, "/");
  x.tracks(10, "Track ");
  PlaylistLists::Names nm(x.pl);
  char b[128];
  TEST_ASSERT_FALSE(nm.trackName(0, b, sizeof b));   // номерів з 0 немає
  TEST_ASSERT_TRUE(nm.trackName(1, b, sizeof b));
  TEST_ASSERT_EQUAL_STRING("Track 1", b);            // без «.mp3» (як у META)
  TEST_ASSERT_TRUE(nm.trackName(10, b, sizeof b));
  TEST_ASSERT_EQUAL_STRING("Track 10", b);
  TEST_ASSERT_FALSE(nm.trackName(11, b, sizeof b));  // поза списком
}

void test_names_long_are_clipped_not_dropped() {
  Fx x;
  x.folder(-1, "/");
  char big[201];
  memset(big, 'z', 200);
  big[200] = 0;
  x.track(big);
  PlaylistLists::Names nm(x.pl);
  char b[ListCodec::kRawNameCap];
  TEST_ASSERT_TRUE(nm.trackName(1, b, sizeof b));          // раніше (trackName) це був би false
  TEST_ASSERT_EQUAL_INT(127, (int)strlen(b));              // обрізано до cap-1
  char page[ListPage::kBuf];
  uint16_t n = 0;
  size_t fl = ListPage::trackPage(page, 5, 1, 1, 1, nm, n);
  Frame f;
  TEST_ASSERT_TRUE(parseFrame(page, fl, f));
  char* a[8];
  TEST_ASSERT_EQUAL_INT(5, splitComma(f.body, a, 8));      // LIST,5,1,1,<імʼя>
  TEST_ASSERT_EQUAL_INT(96, (int)strlen(a[4]));            // імʼя треку ≤ 96 Б
}

void test_cyrillic_name_cut_on_char_boundary() {
  Fx x;
  x.folder(-1, "/");
  char nmb[200] = "A";                                     // 1 Б + 60 × «я» (2 Б) = 121 Б: байт 96 припадає всередину символу
  for (int i = 0; i < 60; i++) strcat(nmb, "я");
  x.track(nmb);
  PlaylistLists::Names nm(x.pl);
  char page[ListPage::kBuf];
  uint16_t n = 0;
  size_t fl = ListPage::trackPage(page, 1, 1, 1, 1, nm, n);
  Frame f;
  TEST_ASSERT_TRUE(parseFrame(page, fl, f));
  char* a[8];
  splitComma(f.body, a, 8);
  TEST_ASSERT_EQUAL_INT(95, (int)strlen(a[4]));            // 1 + 47×2: наступний символ дав би 97
  TEST_ASSERT_TRUE(validUtf8(a[4]));
}

void test_folder_adapter_skips_ancestors_without_tracks() {
  Fx x;
  // порядок Scanner: файли кореня; потім підкаталоги в порядку каталогу, у глибину
  x.folder(-1, "/");                 // 0
  x.tracks(3, "r");                  // 1..3
  x.folder(0, "A");                  // 1: предок без власних треків
  x.folder(1, "B");                  // 2
  x.tracks(2, "b");                  // 4..5
  x.folder(0, "C");                  // 3
  x.tracks(1, "c");                  // 6
  x.folder(0, "X");                  // 4: має власні треки І підпапку
  x.tracks(2, "x");                  // 7..8
  x.folder(4, "Y");                  // 5
  x.tracks(2, "y");                  // 9..10
  TEST_ASSERT_EQUAL_INT(6, x.pl.folders());
  TEST_ASSERT_EQUAL_INT(10, x.pl.tracks());
  PlaylistLists::Folders fo(x.pl);
  TEST_ASSERT_EQUAL_INT(5, fo.count());                    // «папок» у LISTID: A пропущено
  static const struct { const char* nm; int first, cnt; } kExp[5] = {{"/", 1, 3}, {"B", 4, 2}, {"C", 6, 1}, {"X", 7, 2}, {"Y", 9, 2}};
  int sum = 0, next = 1;
  for (int k = 1; k <= 5; k++) {
    uint16_t ft = 0, cnt = 0;
    char nb[ListCodec::kRawNameCap];
    TEST_ASSERT_TRUE(fo.folder((uint16_t)k, ft, cnt, nb, sizeof nb));
    TEST_ASSERT_EQUAL_STRING(kExp[k - 1].nm, nb);
    TEST_ASSERT_EQUAL_INT(kExp[k - 1].first, ft);
    TEST_ASSERT_EQUAL_INT(kExp[k - 1].cnt, cnt);
    TEST_ASSERT_EQUAL_INT(next, ft);                       // діапазони суцільні й не перекриваються
    next += cnt;
    sum += cnt;
  }
  TEST_ASSERT_EQUAL_INT(10, sum);                          // Σ кількостей = число треків
  uint16_t a, b;
  char nb[64];
  TEST_ASSERT_FALSE(fo.folder(0, a, b, nb, sizeof nb));
  TEST_ASSERT_FALSE(fo.folder(6, a, b, nb, sizeof nb));
  TEST_ASSERT_TRUE(ListCodec::foldersConsistent(PlaylistLists::Folders(x.pl), 5, 10));
  // довільний (не послідовний) порядок k дає те саме (курсор не псує пошук)
  TEST_ASSERT_TRUE(fo.folder(4, a, b, nb, sizeof nb));
  TEST_ASSERT_EQUAL_STRING("X", nb);
  TEST_ASSERT_TRUE(fo.folder(2, a, b, nb, sizeof nb));
  TEST_ASSERT_EQUAL_STRING("B", nb);
  TEST_ASSERT_EQUAL_INT(4, a);
}

void test_folder_trailing_empty_after_overflow_is_skipped() {
  Fx x;
  x.folder(-1, "/");
  x.tracks(2, "r");
  x.folder(0, "Empty");  // як при Overflow: папку зареєстровано, а трек не влізло
  PlaylistLists::Folders fo(x.pl);
  TEST_ASSERT_EQUAL_INT(1, fo.count());
  TEST_ASSERT_TRUE(ListCodec::foldersConsistent(fo, 1, 2));
}

void test_folder_name_long_cyrillic_cut_at_48() {
  Fx x;
  char nmb[200] = "";
  for (int i = 0; i < 50; i++) strcat(nmb, "ж");           // 100 Б
  x.folder(-1, "/");
  x.tracks(1, "r");
  x.folder(0, nmb);
  x.tracks(1, "t");
  PlaylistLists::Folders fo(x.pl);
  char page[ListPage::kBuf];
  uint16_t n = 0;
  size_t fl = ListPage::folderPage(page, 1, 2, 1, fo.count(), fo, n);
  Frame f;
  TEST_ASSERT_TRUE(parseFrame(page, fl, f));
  char* a[12];
  TEST_ASSERT_EQUAL_INT(7, splitComma(f.body, a, 12));     // FLIST,id,перший,n,трек,кількість,імʼя
  TEST_ASSERT_EQUAL_INT(48, (int)strlen(a[6]));            // 24 × «ж» = 48 Б рівно
  TEST_ASSERT_TRUE(validUtf8(a[6]));
}

// ================================================================ кадри за прикладами контракту (розд. 8)
void test_contract_examples_list_and_flist() {
  {
    Fx x;
    x.folder(-1, "/");
    x.track("Intro");
    x.track("Song , one");
    x.track("Привіт");
    x.track("Track 04");
    PlaylistLists::Names nm(x.pl);
    char page[ListPage::kBuf];
    uint16_t n = 0;
    size_t fl = ListPage::trackPage(page, 3, 1, 32, 4, nm, n);
    TEST_ASSERT_EQUAL_INT(4, n);
    TEST_ASSERT_EQUAL_STRING("$LIST,3,1,4,Intro,Song %2C one,Привіт,Track 04*38\n", page);
    TEST_ASSERT_EQUAL_INT((int)strlen(page), (int)fl);
  }
  {
    Fx x;                                                   // 3 папки: 12 + 40 + 1183 = 1235 треків
    x.folder(-1, "/");
    x.tracks(12, "a");
    x.folder(0, "Rock");
    x.tracks(40, "b");
    x.folder(0, "Привіт");
    x.tracks(1183, "c");
    TEST_ASSERT_EQUAL_INT(1235, x.pl.tracks());
    PlaylistLists::Folders fo(x.pl);
    TEST_ASSERT_EQUAL_INT(3, fo.count());
    TEST_ASSERT_TRUE(ListCodec::foldersConsistent(fo, 3, 1235));
    char page[ListPage::kBuf];
    uint16_t n = 0;
    size_t fl = ListPage::folderPage(page, 3, 1, 8, 3, fo, n);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_STRING("$FLIST,3,1,3,1,12,/,13,40,Rock,53,1183,Привіт*56\n", page);
    TEST_ASSERT_EQUAL_INT((int)strlen(page), (int)fl);
  }
}

void test_listid_frames_match_contract() {
  char b[ListPage::kIdBuf];
  size_t n = ListPage::listIdFrame(b, 3, 1235, 3, true);
  TEST_ASSERT_EQUAL_STRING("$LISTID,3,1235,3,1*3B\n", b);
  TEST_ASSERT_EQUAL_INT((int)strlen(b), (int)n);
  n = ListPage::listIdFrame(b, 0, 0, 0, false);
  TEST_ASSERT_EQUAL_STRING("$LISTID,0,0,0,0*0F\n", b);
  n = ListPage::listIdFrame(b, 0, 99, 9, true);             // id=0 → усі інші поля 0
  TEST_ASSERT_EQUAL_STRING("$LISTID,0,0,0,0*0F\n", b);
  n = ListPage::listIdFrame(b, 65535, 65535, 65535, true);  // найдовший
  TEST_ASSERT_TRUE(n > 0 && n <= 255);
  Frame f;
  TEST_ASSERT_TRUE(parseFrame(b, n, f));
}

void test_seal_equals_wrapBody() {
  char body[ListCodec::kBodyMax + 1];
  for (size_t len = 1; len <= ListCodec::kBodyMax; len += 7) {
    for (size_t i = 0; i < len; i++) body[i] = (char)('A' + (i * 13 + len) % 26);
    body[len] = 0;
    char w[ListCodec::kFrameBufCap];
    size_t wl = ListCodec::wrapBody(body, len, w, sizeof w);
    char buf[ListPage::kBuf];
    memcpy(buf + 1, body, len + 1);
    size_t sl = ListPage::seal(buf, len);
    TEST_ASSERT_EQUAL_INT((int)wl, (int)sl);
    TEST_ASSERT_EQUAL_STRING(w, buf);
    TEST_ASSERT_TRUE(sl <= 255);
  }
  char buf[ListPage::kBuf];
  TEST_ASSERT_EQUAL_INT(0, (int)ListPage::seal(buf, 0));
  TEST_ASSERT_EQUAL_INT(0, (int)ListPage::seal(buf, ListCodec::kBodyMax + 1));
}

// ================================================================ сторінки: S3 збирає весь список
// 1235 треків у 3 папках, імена різної довжини, з комами, кирилицею; сторінки по 32 (S3 продовжує з перший+n)
void test_paging_collects_every_track_in_order() {
  Fx x;
  x.folder(-1, "/");
  char b[96];
  int total = 0;
  static char expect[1235][100];
  auto add = [&](int cnt, const char* pre) {
    for (int i = 0; i < cnt; i++) {
      int k = total + 1;
      if (k <= 60) {  // різні довжини, коми, кирилиця — лише на початку: 1235 довгих імен не вмістила б арена 16 КБ (відоме обмеження v5)
        switch (k % 4) {
          case 0: snprintf(b, sizeof b, "%s%d, remix", pre, k); break;
          case 1: snprintf(b, sizeof b, "Привіт %s%d", pre, k); break;
          case 2: snprintf(b, sizeof b, "%s%d", pre, k); break;
          default: snprintf(b, sizeof b, "Дуже довге імʼя файлу з кирилицею %s%d", pre, k); break;
        }
      } else {
        snprintf(b, sizeof b, "%s%d", pre, k);
      }
      x.track(b);
      strcpy(expect[total], b);
      total++;
    }
  };
  add(12, "a");
  x.folder(0, "Rock");
  add(40, "b");
  x.folder(0, "Привіт");
  add(1183, "c");
  TEST_ASSERT_EQUAL_INT(1235, x.pl.tracks());
  PlaylistLists::Names nm(x.pl);
  uint16_t next = 1;
  int frames = 0;
  while (next <= 1235) {
    char page[ListPage::kBuf];
    uint16_t n = 0;
    size_t fl = ListPage::trackPage(page, 7, next, 32, 1235, nm, n);
    TEST_ASSERT_TRUE(fl > 0 && fl <= 255);
    Frame f;
    TEST_ASSERT_TRUE(parseFrame(page, fl, f));
    char* a[48];
    int argc = splitComma(f.body, a, 48);
    TEST_ASSERT_EQUAL_STRING("LIST", a[0]);
    TEST_ASSERT_EQUAL_STRING("7", a[1]);
    TEST_ASSERT_EQUAL_INT(next, atoi(a[2]));
    TEST_ASSERT_TRUE(n >= 1 && n <= 32);
    TEST_ASSERT_EQUAL_INT(n, atoi(a[3]));
    TEST_ASSERT_EQUAL_INT(4 + n, argc);
    for (int i = 0; i < n; i++) {
      pctDecode(a[4 + i]);
      TEST_ASSERT_TRUE(validUtf8(a[4 + i]));
      TEST_ASSERT_EQUAL_STRING(expect[next - 1 + i], a[4 + i]);  // усі імена ≤ 96 Б → без обрізання
    }
    next = (uint16_t)(next + n);
    frames++;
  }
  TEST_ASSERT_EQUAL_INT(1236, next);
  TEST_ASSERT_TRUE(frames >= 1235 / 32);
  // хвіст: останній трек, потім перший > треків → n == 0
  uint16_t n = 0;
  char page[ListPage::kBuf];
  TEST_ASSERT_TRUE(ListPage::trackPage(page, 7, 1235, 32, 1235, nm, n) > 0);
  TEST_ASSERT_EQUAL_INT(1, n);
  TEST_ASSERT_EQUAL_INT(0, (int)ListPage::trackPage(page, 7, 1236, 32, 1235, nm, n));
  TEST_ASSERT_EQUAL_INT(0, n);
}

void test_folder_paging_sum_equals_tracks_and_no_overlap() {
  Fx x;
  x.folder(-1, "/");
  x.tracks(5, "r");
  int expectTracks = 5;
  for (int d = 0; d < 40; d++) {                              // 40 підпапок, частина без власних треків
    char nm[24];
    snprintf(nm, sizeof nm, "Папка %d", d);
    x.folder(0, nm);
    int c = (d % 3 == 0) ? 0 : (d % 7) + 1;
    x.tracks(c, "t");
    expectTracks += c;
  }
  PlaylistLists::Folders fo(x.pl);
  const uint16_t F = fo.count();
  TEST_ASSERT_TRUE(ListCodec::foldersConsistent(fo, F, x.pl.tracks()));
  uint16_t next = 1;
  uint32_t sumCnt = 0, nextTrack = 1;
  int frames = 0;
  while (next <= F) {
    char page[ListPage::kBuf];
    uint16_t n = 0;
    size_t fl = ListPage::folderPage(page, 2, next, 32, F, fo, n);
    Frame f;
    TEST_ASSERT_TRUE(fl > 0 && parseFrame(page, fl, f));
    char* a[4 + 3 * 32 + 1];
    int argc = splitComma(f.body, a, 4 + 3 * 32 + 1);
    TEST_ASSERT_EQUAL_INT(4 + 3 * n, argc);
    for (int i = 0; i < n; i++) {
      uint32_t ft = (uint32_t)atoi(a[4 + 3 * i]), cnt = (uint32_t)atoi(a[5 + 3 * i]);
      TEST_ASSERT_EQUAL_UINT32(nextTrack, ft);                // не перекриваються, без дір
      TEST_ASSERT_TRUE(cnt >= 1);
      nextTrack += cnt;
      sumCnt += cnt;
    }
    next = (uint16_t)(next + n);
    frames++;
  }
  TEST_ASSERT_EQUAL_UINT32((uint32_t)x.pl.tracks(), sumCnt);
  TEST_ASSERT_EQUAL_INT(expectTracks, (int)sumCnt);
  TEST_ASSERT_TRUE(frames >= 1);
}

// ================================================================ ListHub: стани, діапазони, власник, id
struct HubFx {
  Fx x;
  ListHub hub;
  uint16_t id = 0;
  void makeList(int tracks, bool trunc = false) {
    x.folder(-1, "/");
    x.tracks(tracks, "t");
    id = hub.onReady(x.pl, trunc, PlaylistLists::Folders(x.pl).count());
  }
};

void test_serve_state_matrix() {
  HubFx h;
  h.makeList(10);
  char buf[ListPage::kBuf];
  struct Row { SrcId s; PlayState st; const char* err; } rows[] = {
      {SrcId::Off, PlayState::Idle, "bad_state"},   {SrcId::BT, PlayState::Play, "bad_state"}, {SrcId::BT, PlayState::Idle, "bad_state"},
      {SrcId::SD, PlayState::Scan, "bad_state"},    {SrcId::USB, PlayState::Scan, "bad_state"}, {SrcId::SD, PlayState::Idle, "no_media"},
      {SrcId::USB, PlayState::Idle, "no_media"},    {SrcId::SD, PlayState::Stop, nullptr},     {SrcId::SD, PlayState::Play, nullptr},
      {SrcId::USB, PlayState::Pause, nullptr},      {SrcId::USB, PlayState::Stop, nullptr}};
  for (const Row& r : rows) {
    for (Op op : {Op::List, Op::FList}) {
      ListHub::Result res = h.hub.serve(op, r.s, r.st, 1, 5, buf);
      if (r.err) {
        TEST_ASSERT_NOT_NULL(res.err);
        TEST_ASSERT_EQUAL_STRING(r.err, res.err);
        TEST_ASSERT_EQUAL_INT(0, (int)res.frameLen);          // помилка → жодного кадру
      } else {
        TEST_ASSERT_NULL(res.err);
        TEST_ASSERT_TRUE(res.frameLen > 0 && res.n >= 1);     // рівно один кадр
      }
    }
  }
}

void test_serve_without_list_is_no_media_and_range_errors() {
  HubFx h;  // список не чинний
  char buf[ListPage::kBuf];
  ListHub::Result r = h.hub.serve(Op::List, SrcId::SD, PlayState::Stop, 1, 5, buf);
  TEST_ASSERT_EQUAL_STRING("no_media", r.err);
  h.makeList(10);
  r = h.hub.serve(Op::List, SrcId::SD, PlayState::Stop, 10, 32, buf);   // останній трек
  TEST_ASSERT_NULL(r.err);
  TEST_ASSERT_EQUAL_INT(1, r.n);
  r = h.hub.serve(Op::List, SrcId::SD, PlayState::Stop, 11, 1, buf);    // перший > треків
  TEST_ASSERT_EQUAL_STRING("bad_arg", r.err);
  r = h.hub.serve(Op::FList, SrcId::SD, PlayState::Stop, 2, 1, buf);    // є одна папка
  TEST_ASSERT_EQUAL_STRING("bad_arg", r.err);
  r = h.hub.serve(Op::FList, SrcId::SD, PlayState::Stop, 1, 1, buf);
  TEST_ASSERT_NULL(r.err);
  // порядок перевірок: синтаксис -> стан -> діапазон
  r = h.hub.serve(Op::List, SrcId::SD, PlayState::Scan, 0, 5, buf);     // LIST,0,5 у scan → bad_arg
  TEST_ASSERT_EQUAL_STRING("bad_arg", r.err);
  r = h.hub.serve(Op::List, SrcId::SD, PlayState::Scan, 1, 5, buf);     // LIST,1,5 у scan → bad_state
  TEST_ASSERT_EQUAL_STRING("bad_state", r.err);
  r = h.hub.serve(Op::List, SrcId::SD, PlayState::Stop, 5000, 1, buf);  // діапазон — останній
  TEST_ASSERT_EQUAL_STRING("bad_arg", r.err);
  r = h.hub.serve(Op::List, SrcId::BT, PlayState::Play, 5000, 1, buf);  // стан раніше за діапазон
  TEST_ASSERT_EQUAL_STRING("bad_state", r.err);
  r = h.hub.serve(Op::List, SrcId::SD, PlayState::Stop, 1, 33, buf);    // кількість > 32 (захисно)
  TEST_ASSERT_EQUAL_STRING("bad_arg", r.err);
}

// check() ≡ ListCodec::decide після синтаксису (перебір усіх комбінацій)
void test_check_matches_codec_decide() {
  const SrcId srcs[] = {SrcId::Off, SrcId::BT, SrcId::SD, SrcId::USB};
  const PlayState sts[] = {PlayState::Idle, PlayState::Scan, PlayState::Stop, PlayState::Play, PlayState::Pause};
  const uint16_t tr[] = {0, 10}, fo[] = {0, 3}, ids[] = {0, 3};
  const uint16_t firsts[] = {1, 3, 4, 10, 11, 5000};
  const uint16_t counts[] = {1, 5, 32};
  int combos = 0;
  for (SrcId s : srcs) for (PlayState st : sts) for (uint16_t t : tr) for (uint16_t f : fo) for (uint16_t id : ids)
    for (uint16_t a : firsts) for (uint16_t c : counts) for (Op op : {Op::List, Op::FList}) {
      ListCodec::Ctx ctx{s, st, id, t, f};
      char sa[8], sb[8];
      snprintf(sa, sizeof sa, "%u", a);
      snprintf(sb, sizeof sb, "%u", c);
      const char* argv[2] = {sa, sb};
      ListCodec::Args args;
      Verdict want = ListCodec::decide(op, argv, 2, false, ctx, parseU, args);
      Verdict got = ListPage::check(op, ctx, a, c);
      TEST_ASSERT_EQUAL_INT((int)want, (int)got);
      combos++;
    }
  TEST_ASSERT_TRUE(combos > 1000);
}

void test_hub_owner_and_listid_sequence() {
  Fx a;                                    // «власник» 1 (напр., SD)
  a.folder(-1, "/");
  a.tracks(3, "t");
  Playlist other;                          // «власник» 2 (напр., USB) — той самий тип; для ListHub важлива лише ідентичність
  ListHub hub;
  TEST_ASSERT_EQUAL_INT(0, hub.id());
  TEST_ASSERT_FALSE(hub.onLost(&a.pl));    // списку не було → події 0 немає
  uint16_t i1 = hub.onReady(a.pl, false, 1);
  TEST_ASSERT_EQUAL_INT(1, i1);            // перший id = 1, не 0
  TEST_ASSERT_EQUAL_INT(1, hub.id());
  TEST_ASSERT_EQUAL_INT(3, hub.tracks());
  TEST_ASSERT_FALSE(hub.truncated());
  TEST_ASSERT_FALSE(hub.onLost(&other));   // чужий власник: список не скидається
  TEST_ASSERT_EQUAL_INT(1, hub.id());
  TEST_ASSERT_TRUE(hub.onLost(&a.pl));     // один раз LISTID,0
  TEST_ASSERT_EQUAL_INT(0, hub.id());
  TEST_ASSERT_EQUAL_INT(0, hub.tracks());
  TEST_ASSERT_FALSE(hub.onLost(&a.pl));    // повторно — нічого (одноразово)
  uint16_t i2 = hub.onReady(a.pl, true, 1);
  TEST_ASSERT_EQUAL_INT(2, i2);            // id не повторюється після скидання
  TEST_ASSERT_TRUE(hub.truncated());       // Overflow → обрізано
  uint16_t i3 = hub.onReady(a.pl, false, 1);  // новий чинний список без втрати: +1, без події 0
  TEST_ASSERT_EQUAL_INT(3, i3);
  TEST_ASSERT_FALSE(hub.truncated());
}

void test_listid_wraps_65535_to_1() {
  Fx a;
  a.folder(-1, "/");
  a.tracks(1, "t");
  ListHub hub;
  uint16_t id = 0;
  for (uint32_t k = 1; k <= 65535; k++) id = hub.onReady(a.pl, false, 1);
  TEST_ASSERT_EQUAL_INT(65535, id);
  id = hub.onReady(a.pl, false, 1);
  TEST_ASSERT_EQUAL_INT(1, id);            // 65535 → 1, 0 зарезервовано
  TEST_ASSERT_TRUE(hub.onLost(&a.pl));
  id = hub.onReady(a.pl, false, 1);
  TEST_ASSERT_EQUAL_INT(2, id);
}

// ================================================================ повний стан
struct Rec {
  const char* seq[16];
  int n = 0;
  void add(const char* s) { seq[n++] = s; }
  void state() { add("STATE"); }
  void media() { add("MEDIA"); }
  void bt() { add("BT"); }
  void scope() { add("SCOPE"); }
  void autostart() { add("AUTOSTART"); }
  void listId() { add("LISTID"); }
  void info() { add("TRACK"); add("FOLDER"); add("META"); add("TIME"); }
};

void test_full_state_order() {
  Rec r;
  ListSeq::emitFull(r);
  TEST_ASSERT_EQUAL_INT((int)ListCodec::kFullStateCount, r.n);
  for (int i = 0; i < r.n; i++) TEST_ASSERT_EQUAL_STRING(ListCodec::kFullStateOrder[i], r.seq[i]);
  TEST_ASSERT_EQUAL_STRING("LISTID", r.seq[5]);              // перед TRACK, завжди
  TEST_ASSERT_EQUAL_STRING("TRACK", r.seq[6]);
}

// ================================================================ без звернень до носія й без heap
void test_no_heap_during_list_flist_listid() {
  HubFx h;
  h.makeList(300);
  char buf[ListPage::kBuf];
  const unsigned n0 = s_newCalls;
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 33)
  const size_t heap0 = mallinfo2().uordblks;
#endif
#endif
  for (int i = 0; i < 200; i++) {
    ListHub::Result r = h.hub.serve((i & 1) ? Op::FList : Op::List, SrcId::SD, PlayState::Play, (uint16_t)((i & 1) ? 1 : 1 + (i % 7)), 32, buf);
    TEST_ASSERT_NULL(r.err);
    char ib[ListPage::kIdBuf];
    TEST_ASSERT_TRUE(ListPage::listIdFrame(ib, h.hub.id(), h.hub.tracks(), h.hub.folders(), false) > 0);
  }
  TEST_ASSERT_EQUAL_UINT32(n0, s_newCalls);                  // жодного operator new
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 33)
  TEST_ASSERT_EQUAL_UINT32((uint32_t)heap0, (uint32_t)mallinfo2().uordblks);  // і жодного malloc
#endif
#endif
}

// Найгірший випадок: 32 імені з кінця одного великого каталогу. Лише контроль, що кадр коректний і ≤ 255 Б (час — на залізі, DBG,link).
void test_worst_page_valid() {
  HubFx h;
  h.x.folder(-1, "/");
  h.x.tracks(1235, "n");
  h.id = h.hub.onReady(h.x.pl, false, PlaylistLists::Folders(h.x.pl).count());
  char buf[ListPage::kBuf];
  ListHub::Result r = h.hub.serve(Op::List, SrcId::USB, PlayState::Play, 1204, 32, buf);
  TEST_ASSERT_NULL(r.err);
  TEST_ASSERT_EQUAL_INT(32, r.n);
  TEST_ASSERT_TRUE(r.frameLen <= 255);
  Frame f;
  TEST_ASSERT_TRUE(parseFrame(buf, r.frameLen, f));
}

}  // namespace

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_names_one_based_and_bounds);
  RUN_TEST(test_names_long_are_clipped_not_dropped);
  RUN_TEST(test_cyrillic_name_cut_on_char_boundary);
  RUN_TEST(test_folder_adapter_skips_ancestors_without_tracks);
  RUN_TEST(test_folder_trailing_empty_after_overflow_is_skipped);
  RUN_TEST(test_folder_name_long_cyrillic_cut_at_48);
  RUN_TEST(test_contract_examples_list_and_flist);
  RUN_TEST(test_listid_frames_match_contract);
  RUN_TEST(test_seal_equals_wrapBody);
  RUN_TEST(test_paging_collects_every_track_in_order);
  RUN_TEST(test_folder_paging_sum_equals_tracks_and_no_overlap);
  RUN_TEST(test_serve_state_matrix);
  RUN_TEST(test_serve_without_list_is_no_media_and_range_errors);
  RUN_TEST(test_check_matches_codec_decide);
  RUN_TEST(test_hub_owner_and_listid_sequence);
  RUN_TEST(test_listid_wraps_65535_to_1);
  RUN_TEST(test_full_state_order);
  RUN_TEST(test_no_heap_during_list_flist_listid);
  RUN_TEST(test_worst_page_valid);
  return UNITY_END();
}
