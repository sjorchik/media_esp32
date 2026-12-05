// M11b: ListCodec (proto/list_codec.h) — збирачі LIST/FLIST/LISTID, лічильник LISTID, матриця станів, перевірка аргументів,
// приклади кадрів розд. 8 контракту v5 через справжню proto::xorSum. Пункти розд. 9 чернетки: (1)-(5), чисті частини (6)-(7).
// ВІДКЛАДЕНО до M11c (потребують SourceManager/роутера/IMedia або зміненого proto_table.h):
//   (1) таблиця kCmds: арність LIST=2, FLIST=2, PLAYFILE=1..2 (потрібна зміна proto_table.h; тут арність перевіряє ListCodec::parseArgs);
//   (7) SHUF 0/1 і SCOPE 0/1 при PLAYFILE між папками, REP без змін, один запис резюме NVS;  (8) нуль звернень до носія під час LIST/FLIST.
#include <stdio.h>
#include <string.h>

#include <initializer_list>

#include <unity.h>

#include "proto/frame.h"
#include "proto/list_codec.h"

using namespace ListCodec;

void setUp() {}
void tearDown() {}

// ---------- Фейкові джерела даних ----------
struct FakeNames {
  const char* const* names;
  uint16_t n;
  bool trackName(uint16_t num, char* out, size_t cap) const {
    if (num < 1 || num > n) return false;
    strncpy(out, names[num - 1], cap - 1);
    out[cap - 1] = 0;
    return true;
  }
};

struct FakeFolders {
  struct F { uint16_t first, count; const char* name; };
  const F* f;
  uint16_t n;
  bool folder(uint16_t k, uint16_t& ft, uint16_t& cnt, char* name, size_t cap) const {
    if (k < 1 || k > n) return false;
    ft = f[k - 1].first;
    cnt = f[k - 1].count;
    strncpy(name, f[k - 1].name, cap - 1);
    name[cap - 1] = 0;
    return true;
  }
};

struct RepeatName {  // однакове імʼя для всіх номерів 1..n
  const char* s;
  uint16_t n;
  bool trackName(uint16_t num, char* out, size_t cap) const {
    if (num < 1 || num > n) return false;
    strncpy(out, s, cap - 1);
    out[cap - 1] = 0;
    return true;
  }
};

struct RepeatFolder {  // папка k: перший трек 1000+k (4 цифри), 1000 треків, імʼя s
  const char* s;
  uint16_t n;
  bool folder(uint16_t k, uint16_t& ft, uint16_t& cnt, char* name, size_t cap) const {
    if (k < 1 || k > n) return false;
    ft = (uint16_t)(1000 + k);
    cnt = 1000;
    strncpy(name, s, cap - 1);
    name[cap - 1] = 0;
    return true;
  }
};

// ТИМЧАСОВИЙ строгий парсер для цього тесту (proto/cmd_args.* не було серед наданих файлів). У M11c parseArgs отримає наявну
// функцію; тут перевіряється лише контракт модуля «розбір не вдався -> BadArg». Правила: лише цифри 0-9, без знака/пробілів/0x, без переповнення.
static bool strictU(const char* s, uint32_t& v) {
  if (!s || !*s) return false;
  uint64_t r = 0;
  for (; *s; s++) {
    if (*s < '0' || *s > '9') return false;
    r = r * 10 + (uint64_t)(*s - '0');
    if (r > 0xFFFFFFFFull) return false;
  }
  v = (uint32_t)r;
  return true;
}

static Verdict run(Op op, std::initializer_list<const char*> a, const Ctx& c, bool tooMany = false) {
  const char* argv[10] = {nullptr};
  size_t n = 0;
  for (const char* s : a) argv[n++] = s;
  Args out;
  return decide(op, argv, n, tooMany, c, strictU, out);
}

#define EXPECT_V(e, expr) TEST_ASSERT_EQUAL_INT((int)(e), (int)(expr))


// ---------- Допоміжне ----------
// Перевірка суми кадру "$BODY*XX": рахуємо справжньою proto::xorSum, довжина з LF ≤ 255.
static void checkFrame(const char* frame) {
  size_t L = strlen(frame);
  TEST_ASSERT_TRUE(L >= 6 && frame[0] == '$');
  TEST_ASSERT_TRUE(L + 1 <= 255);  // + LF
  const char* star = strrchr(frame, '*');
  TEST_ASSERT_TRUE(star != nullptr && strlen(star) == 3);
  uint8_t x = proto::xorSum(frame + 1, (size_t)(star - frame - 1));
  char hex[3];
  snprintf(hex, sizeof hex, "%02X", x);
  TEST_ASSERT_EQUAL_STRING(hex, star + 1);
}

static void expectWrapped(const char* body, size_t len, const char* expectedFrame) {
  char fr[kFrameBufCap];
  size_t fl = wrapBody(body, len, fr, sizeof fr);
  TEST_ASSERT_TRUE(fl > 0);
  char want[kFrameBufCap];
  snprintf(want, sizeof want, "%s\n", expectedFrame);
  TEST_ASSERT_EQUAL_STRING(want, fr);
  TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(want), (uint32_t)fl);
}

// ---------- (2) приклади розд. 8 контракту v5 + приклади v4 ----------
static void test_example_frames_checksum() {
  static const char* const kV5[] = {
      "$LIST,1,16*34", "$LIST,1201,32*01", "$FLIST,1,8*4D", "$PLAYFILE,57*2C", "$PLAYFILE,57,3*33", "$HELLO,5*5B",
      "$LISTID,3,1235,3,1*3B", "$LISTID,0,0,0,0*0F",
      "$LIST,3,1,4,Intro,Song %2C one,Привіт,Track 04*38",
      "$FLIST,3,1,3,1,12,/,13,40,Rock,53,1183,Привіт*56",
      "$ERR,bad_state,LIST*08", "$ERR,no_media,LIST*7D", "$ERR,bad_arg,LIST*0B", "$ERR,bad_arg,FLIST*4D",
      "$ERR,bad_state,PLAYFILE*08", "$ERR,bad_arg,PLAYFILE*0B", "$ERR,stale_list,PLAYFILE*75"};
  static const char* const kV4[] = {"$HB,1*17", "$PLAY*04", "$SRC,sd*79", "$STATE,sd,play,0,0*44", "$LVL,sd,-20*6E",
                                    "$BTPAIR*1C", "$BTFORGET*1B", "$BT,pairing,*7C", "$SCOPE,1*57", "$AUTOSTART,0*53"};
  for (const char* f : kV5) checkFrame(f);
  for (const char* f : kV4) checkFrame(f);
  TEST_ASSERT_EQUAL_UINT32(17, sizeof kV5 / sizeof kV5[0]);
  TEST_ASSERT_EQUAL_UINT32(10, sizeof kV4 / sizeof kV4[0]);
}

static void test_bad_checksum_detected() {
  // стара сума від LISTID з 7 папками (…,7,1*3F) для нового тіла (…,3,1) вже невірна
  const char* body = "LISTID,3,1235,3,1";
  TEST_ASSERT_TRUE(proto::xorSum(body, strlen(body)) != 0x3F);
  TEST_ASSERT_EQUAL_UINT8(0x3B, proto::xorSum(body, strlen(body)));
}

// ---------- (3) збирач LIST ----------
static void test_list_example_frame() {
  const char* nm[] = {"Intro", "Song , one", "Привіт", "Track 04"};
  FakeNames fn{nm, 4};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 3, 1, 16, 4, fn);
  TEST_ASSERT_EQUAL_UINT16(4, b.n);
  TEST_ASSERT_EQUAL_STRING("LIST,3,1,4,Intro,Song %2C one,Привіт,Track 04", buf);
  TEST_ASSERT_EQUAL_UINT32(strlen(buf), b.len);
  expectWrapped(buf, b.len, "$LIST,3,1,4,Intro,Song %2C one,Привіт,Track 04*38");
}

static void test_list_budget_40_bytes() {
  char name[41];
  memset(name, 'a', 40);
  name[40] = 0;
  RepeatName rn{name, 100};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 3, 1, 32, 100, rn);
  TEST_ASSERT_EQUAL_UINT16(5, b.n);  // 10 + 5*41 = 215; 6-й дав би 256 > 250
  TEST_ASSERT_EQUAL_UINT32(215, b.len);
  TEST_ASSERT_TRUE(b.len <= kBodyMax);
}

static void test_list_budget_header_digit_rollover() {
  // імʼя 23 Б: 9 елементів = 10 + 9*24 = 226; 10-й дав би 11 + 240 = 251 > 250 (заголовок росте на цифру n). Без обліку було б 250 і помилка.
  char name[24];
  memset(name, 'b', 23);
  name[23] = 0;
  RepeatName rn{name, 100};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 3, 1, 32, 100, rn);
  TEST_ASSERT_EQUAL_UINT16(9, b.n);
  TEST_ASSERT_EQUAL_UINT32(226, b.len);
  // імʼя 20 Б: n=11 (заголовок 11): 11 + 11*21 = 242, 12-й = 263
  char n20[21];
  memset(n20, 'c', 20);
  n20[20] = 0;
  RepeatName r2{n20, 100};
  b = buildList(buf, sizeof buf, 3, 1, 32, 100, r2);
  TEST_ASSERT_EQUAL_UINT16(11, b.n);
  TEST_ASSERT_EQUAL_UINT32(242, b.len);
}

static void test_list_escaping() {
  const char* nm[] = {"a,b", "50%", "x*y", "$z", "l1\nl2"};
  FakeNames fn{nm, 5};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 1, 1, 5, 5, fn);
  TEST_ASSERT_EQUAL_UINT16(5, b.n);
  TEST_ASSERT_EQUAL_STRING("LIST,1,1,5,a%2Cb,50%25,x%2Ay,%24z,l1%0Al2", buf);
}

static void test_list_cyrillic_cut_on_utf8_boundary() {
  char name[130];
  size_t p = 0;
  name[p++] = 'a';
  for (int i = 0; i < 60; i++) { name[p++] = (char)0xD0; name[p++] = (char)0xB6; }  // 60 × «ж» (2 Б)
  name[p] = 0;
  RepeatName rn{name, 3};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 1, 1, 1, 3, rn);
  TEST_ASSERT_EQUAL_UINT16(1, b.n);
  const char* hdr = "LIST,1,1,1,";
  size_t h = strlen(hdr);
  TEST_ASSERT_EQUAL_UINT32(h + 95, b.len);  // 1 + 47*2 = 95 ≤ 96; 48-та «ж» дала б 97
  TEST_ASSERT_EQUAL_UINT8(0xD0, (uint8_t)buf[b.len - 2]);
  TEST_ASSERT_EQUAL_UINT8(0xB6, (uint8_t)buf[b.len - 1]);
}

static void test_list_too_long_first_name_still_n1() {
  char name[130];
  memset(name, ',', 128);
  name[128] = 0;  // 128 ком: сире імʼя 128 Б -> 96 Б -> 288 Б після екранування
  RepeatName rn{name, 5};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 3, 1, 32, 5, rn);
  TEST_ASSERT_EQUAL_UINT16(1, b.n);
  TEST_ASSERT_TRUE(b.len <= kBodyMax);
  TEST_ASSERT_EQUAL_UINT32(10 + 1 + 79 * 3, b.len);  // "LIST,3,1,1" + ',' + 79 × "%2C" (обрізано по межі escape)
  TEST_ASSERT_EQUAL_STRING("%2C", buf + b.len - 3);
}

static void test_list_tail_and_bad_ranges() {
  char nm0[2] = "x";
  const char* nm[10];
  for (int i = 0; i < 10; i++) nm[i] = nm0;
  FakeNames fn{nm, 10};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 7, 8, 32, 10, fn);  // хвіст: 8, 9, 10
  TEST_ASSERT_EQUAL_UINT16(3, b.n);
  TEST_ASSERT_EQUAL_STRING("LIST,7,8,3,x,x,x", buf);
  b = buildList(buf, sizeof buf, 7, 10, 5, 10, fn);  // останній елемент
  TEST_ASSERT_EQUAL_UINT16(1, b.n);
  TEST_ASSERT_EQUAL_UINT16(0, buildList(buf, sizeof buf, 7, 11, 5, 10, fn).n);  // перший > треків
  TEST_ASSERT_EQUAL_UINT16(0, buildList(buf, sizeof buf, 7, 0, 5, 10, fn).n);
  TEST_ASSERT_EQUAL_UINT16(0, buildList(buf, sizeof buf, 7, 1, 0, 10, fn).n);
  TEST_ASSERT_EQUAL_UINT16(0, buildList(buf, sizeof buf, 7, 1, 33, 10, fn).n);
  char small[100];
  TEST_ASSERT_EQUAL_UINT16(0, buildList(small, sizeof small, 7, 1, 5, 10, fn).n);  // замалий буфер
}

static void test_list_missing_name_gives_empty_field() {
  const char* nm[] = {"A", "B"};
  FakeNames fn{nm, 2};
  char buf[kBufCap];
  Built b = buildList(buf, sizeof buf, 2, 1, 3, 3, fn);  // трек 3 відсутній в accessor
  TEST_ASSERT_EQUAL_UINT16(3, b.n);
  TEST_ASSERT_EQUAL_STRING("LIST,2,1,3,A,B,", buf);
}

static void test_list_frames_always_fit_255() {
  const size_t lens[] = {1, 8, 19, 23, 40, 96};
  char buf[kBufCap], fr[kFrameBufCap];
  for (size_t L : lens) {
    char name[100];
    memset(name, 'q', L);
    name[L] = 0;
    RepeatName rn{name, 65535};
    for (uint16_t first : {(uint16_t)1, (uint16_t)1201, (uint16_t)65000}) {
      Built b = buildList(buf, sizeof buf, 65535, first, 32, 65535, rn);
      TEST_ASSERT_TRUE(b.n >= 1);
      TEST_ASSERT_TRUE(b.len <= kBodyMax);
      size_t fl = wrapBody(buf, b.len, fr, sizeof fr);
      TEST_ASSERT_TRUE(fl > 0 && fl <= kFrameMax);
    }
  }
}

// ---------- (4) збирач FLIST ----------
static const FakeFolders::F kF3[] = {{1, 12, "/"}, {13, 40, "Rock"}, {53, 1183, "Привіт"}};

static void test_flist_example_frame_and_ranges() {
  FakeFolders ff{kF3, 3};
  char buf[kBufCap];
  Built b = buildFolderList(buf, sizeof buf, 3, 1, 8, 3, ff);
  TEST_ASSERT_EQUAL_UINT16(3, b.n);
  TEST_ASSERT_EQUAL_STRING("FLIST,3,1,3,1,12,/,13,40,Rock,53,1183,Привіт", buf);
  expectWrapped(buf, b.len, "$FLIST,3,1,3,1,12,/,13,40,Rock,53,1183,Привіт*56");
  TEST_ASSERT_TRUE(foldersConsistent(ff, 3, 1235));  // Σ12+40+1183 = 1235 = «треків» з LISTID
  // LISTID для тих самих чисел
  char lb[40];
  size_t ll = buildListId(lb, sizeof lb, 3, 1235, 3, true);
  TEST_ASSERT_EQUAL_STRING("LISTID,3,1235,3,1", lb);
  expectWrapped(lb, ll, "$LISTID,3,1235,3,1*3B");
}

static void test_flist_consistency_detects_errors() {
  const FakeFolders::F gap[] = {{1, 12, "/"}, {14, 40, "Rock"}};       // щілина
  const FakeFolders::F overlap[] = {{1, 12, "/"}, {12, 40, "Rock"}};   // перекриття
  const FakeFolders::F zero[] = {{1, 12, "/"}, {13, 0, "Empty"}};      // папка без треків
  const FakeFolders::F late[] = {{2, 12, "/"}};                        // не з треку 1
  TEST_ASSERT_FALSE(foldersConsistent(FakeFolders{gap, 2}, 2, 52));
  TEST_ASSERT_FALSE(foldersConsistent(FakeFolders{overlap, 2}, 2, 52));
  TEST_ASSERT_FALSE(foldersConsistent(FakeFolders{zero, 2}, 2, 12));
  TEST_ASSERT_FALSE(foldersConsistent(FakeFolders{late, 1}, 1, 13));
  TEST_ASSERT_FALSE(foldersConsistent(FakeFolders{kF3, 3}, 3, 1234));  // Σ ≠ треків
  TEST_ASSERT_TRUE(foldersConsistent(FakeFolders{kF3, 3}, 3, 1235));
}

static void test_flist_budget_and_name_limit() {
  char name[49];
  memset(name, 'a', 48);
  name[48] = 0;
  RepeatFolder rf{name, 100};
  char buf[kBufCap];
  Built b = buildFolderList(buf, sizeof buf, 3, 1, 32, 100, rf);
  TEST_ASSERT_EQUAL_UINT16(4, b.n);  // 11 + 4*59 = 247; 5-й дав би 306
  TEST_ASSERT_EQUAL_UINT32(247, b.len);
  // імʼя 60 Б обрізається до 48 Б (як FOLDER)
  char longName[61];
  memset(longName, 'z', 60);
  longName[60] = 0;
  const FakeFolders::F one[] = {{1, 5, longName}};
  b = buildFolderList(buf, sizeof buf, 1, 1, 1, 1, FakeFolders{one, 1});
  TEST_ASSERT_EQUAL_STRING("FLIST,1,1,1,1,5,zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", buf);
  TEST_ASSERT_EQUAL_UINT32(strlen("FLIST,1,1,1,1,5,") + 48, b.len);
}

static void test_flist_escaping_and_ranges() {
  const FakeFolders::F f[] = {{1, 2, "A,B"}, {3, 4, "C*D"}};
  char buf[kBufCap];
  Built b = buildFolderList(buf, sizeof buf, 9, 2, 5, 2, FakeFolders{f, 2});  // з другої папки
  TEST_ASSERT_EQUAL_UINT16(1, b.n);
  TEST_ASSERT_EQUAL_STRING("FLIST,9,2,1,3,4,C%2AD", buf);
  TEST_ASSERT_EQUAL_UINT16(0, buildFolderList(buf, sizeof buf, 9, 3, 5, 2, FakeFolders{f, 2}).n);  // перший > папок
}

// ---------- (5) LISTID ----------
static void test_listid_increment_and_wrap() {
  ListIdCounter c;
  TEST_ASSERT_EQUAL_UINT16(0, c.current());
  TEST_ASSERT_EQUAL_UINT16(1, c.onNewList(false));
  TEST_ASSERT_EQUAL_UINT16(2, c.onNewList(false));  // заміна без скидання: +1, події «втрачено» немає
  for (uint32_t i = 3; i <= 65535; i++) c.onNewList(false);
  TEST_ASSERT_EQUAL_UINT16(65535, c.current());
  TEST_ASSERT_EQUAL_UINT16(1, c.onNewList(false));  // 65535 -> 1, не 0
  TEST_ASSERT_EQUAL_UINT16(2, c.onNewList(false));
}

static void test_listid_lost_once_and_no_reuse() {
  ListIdCounter c;
  TEST_ASSERT_FALSE(c.onInvalidate());  // списку не було -> події немає
  c.onNewList(false);
  TEST_ASSERT_TRUE(c.onInvalidate());   // перший раз — шлемо LISTID,0,0,0,0
  TEST_ASSERT_EQUAL_UINT16(0, c.current());
  TEST_ASSERT_FALSE(c.onInvalidate());  // повторно — ні (одноразово)
  TEST_ASSERT_FALSE(c.onInvalidate());
  TEST_ASSERT_EQUAL_UINT16(2, c.onNewList(false));  // id не повторюється після скидання (1 уже було)
  TEST_ASSERT_TRUE(c.onInvalidate());
}

static void test_listid_truncated_flag() {
  ListIdCounter c;
  c.onNewList(true);
  TEST_ASSERT_TRUE(c.truncated());
  c.onNewList(false);
  TEST_ASSERT_FALSE(c.truncated());
  c.onNewList(true);
  c.onInvalidate();
  TEST_ASSERT_FALSE(c.truncated());
}

static void test_listid_body_and_full_state_order() {
  char b[40];
  TEST_ASSERT_EQUAL_UINT32(strlen("LISTID,0,0,0,0"), buildListId(b, sizeof b, 0, 77, 5, true));  // id=0 -> решта 0
  TEST_ASSERT_EQUAL_STRING("LISTID,0,0,0,0", b);
  buildListId(b, sizeof b, 65535, 65535, 65535, false);
  TEST_ASSERT_EQUAL_STRING("LISTID,65535,65535,65535,0", b);
  expectWrapped("LISTID,0,0,0,0", 14, "$LISTID,0,0,0,0*0F");
  // порядок повного стану: ..., AUTOSTART, LISTID, TRACK, ...
  TEST_ASSERT_EQUAL_UINT32(10, kFullStateCount);
  size_t iA = 99, iL = 99, iT = 99;
  for (size_t i = 0; i < kFullStateCount; i++) {
    if (!strcmp(kFullStateOrder[i], "AUTOSTART")) iA = i;
    if (!strcmp(kFullStateOrder[i], "LISTID")) iL = i;
    if (!strcmp(kFullStateOrder[i], "TRACK")) iT = i;
  }
  TEST_ASSERT_EQUAL_UINT32(iA + 1, iL);
  TEST_ASSERT_EQUAL_UINT32(iL + 1, iT);
  TEST_ASSERT_EQUAL_STRING("STATE", kFullStateOrder[0]);
  TEST_ASSERT_EQUAL_STRING("TIME", kFullStateOrder[kFullStateCount - 1]);
}

// ---------- (6) матриця станів ----------
static void test_state_matrix() {
  const SrcId srcs[] = {SrcId::Off, SrcId::BT, SrcId::SD, SrcId::USB};
  const PlayState sts[] = {PlayState::Idle, PlayState::Scan, PlayState::Stop, PlayState::Play, PlayState::Pause};
  const Op ops[] = {Op::List, Op::FList, Op::PlayFile};
  for (Op op : ops) {
    for (SrcId s : srcs) {
      for (PlayState st : sts) {
        Verdict want;
        if (s == SrcId::Off || s == SrcId::BT) want = Verdict::BadState;
        else if (st == PlayState::Scan) want = Verdict::BadState;
        else if (st == PlayState::Idle) want = Verdict::NoMedia;
        else want = Verdict::Ok;
        EXPECT_V(want, gate(op, s, st));
      }
    }
  }
}

// ---------- (1) аргументи, (6)-(7) чисті частини ----------
static const Ctx kOk = {SrcId::SD, PlayState::Play, 3, 1235, 3};

static void test_args_list() {
  EXPECT_V(Verdict::Ok, run(Op::List, {"1", "16"}, kOk));
  EXPECT_V(Verdict::Ok, run(Op::List, {"1201", "32"}, kOk));
  EXPECT_V(Verdict::Ok, run(Op::List, {"1235", "1"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1"}, kOk));              // LIST,1
  EXPECT_V(Verdict::BadArg, run(Op::List, {"0", "5"}, kOk));         // LIST,0,5
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1", "33"}, kOk));        // LIST,1,33
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1", "0"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1", "2", "3"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"+1", "5"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1", "5"}, kOk, true));   // tooMany
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1236", "1"}, kOk));      // перший > треків
  EXPECT_V(Verdict::BadArg, run(Op::List, {"", "1"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"1.5", "1"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"0x10", "1"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::List, {"-1", "1"}, kOk));
}

static void test_args_flist() {
  EXPECT_V(Verdict::Ok, run(Op::FList, {"1", "8"}, kOk));
  EXPECT_V(Verdict::Ok, run(Op::FList, {"3", "1"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::FList, {"4", "1"}, kOk));        // перший > папок (3)
  EXPECT_V(Verdict::BadArg, run(Op::FList, {"1"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::FList, {"1", "33"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::FList, {"0", "5"}, kOk));
}

static void test_args_playfile_and_stale() {
  EXPECT_V(Verdict::Ok, run(Op::PlayFile, {"57"}, kOk));
  EXPECT_V(Verdict::Ok, run(Op::PlayFile, {"57", "3"}, kOk));        // id збігається
  EXPECT_V(Verdict::Ok, run(Op::PlayFile, {"1235", "3"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {"0"}, kOk));          // PLAYFILE,0
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {"+1"}, kOk));         // PLAYFILE,+1
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {"1", "2", "3"}, kOk));// PLAYFILE,1,2,3
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {"1236"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {"57", "65536"}, kOk));
  EXPECT_V(Verdict::BadArg, run(Op::PlayFile, {"57", "x"}, kOk));
  EXPECT_V(Verdict::StaleList, run(Op::PlayFile, {"57", "4"}, kOk)); // чужий id
  EXPECT_V(Verdict::StaleList, run(Op::PlayFile, {"57", "0"}, kOk));
  EXPECT_V(Verdict::StaleList, run(Op::PlayFile, {"1236", "4"}, kOk));  // stale раніше за діапазон
}

static void test_check_order() {
  Ctx scan = {SrcId::SD, PlayState::Scan, 0, 0, 0};
  Ctx idle = {SrcId::USB, PlayState::Idle, 0, 0, 0};
  Ctx off = {SrcId::Off, PlayState::Idle, 0, 0, 0};
  Ctx bt = {SrcId::BT, PlayState::Stop, 0, 0, 0};
  EXPECT_V(Verdict::BadArg, run(Op::List, {"0", "5"}, scan));        // (1) аргументи раніше за стан
  EXPECT_V(Verdict::BadState, run(Op::List, {"1", "5"}, scan));
  EXPECT_V(Verdict::NoMedia, run(Op::List, {"1", "5"}, idle));
  EXPECT_V(Verdict::BadState, run(Op::FList, {"1", "5"}, off));
  EXPECT_V(Verdict::BadState, run(Op::PlayFile, {"1"}, bt));
  EXPECT_V(Verdict::BadState, run(Op::PlayFile, {"1", "9"}, scan));  // (2) стан раніше за stale
  Ctx empty = {SrcId::SD, PlayState::Stop, 0, 0, 0};                 // дозволений стан, але списку немає
  EXPECT_V(Verdict::NoMedia, run(Op::List, {"1", "5"}, empty));
}

static void test_playfile_kind() {
  TEST_ASSERT_EQUAL_INT((int)PlayKind::Restart, (int)playKind(57, 57));
  TEST_ASSERT_EQUAL_INT((int)PlayKind::Start, (int)playKind(57, 56));
  TEST_ASSERT_EQUAL_INT((int)PlayKind::Start, (int)playKind(1, 0));
}

static void test_wrap_limits() {
  char body[260], fr[kFrameBufCap + 8];
  memset(body, 'x', sizeof body);
  TEST_ASSERT_EQUAL_UINT32(255, wrapBody(body, 250, fr, sizeof fr));
  TEST_ASSERT_EQUAL_UINT32(0, wrapBody(body, 251, fr, sizeof fr));
  TEST_ASSERT_EQUAL_UINT32(0, wrapBody(body, 10, fr, 10));
  TEST_ASSERT_EQUAL_UINT32(0, wrapBody(body, 0, fr, sizeof fr));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_example_frames_checksum);
  RUN_TEST(test_bad_checksum_detected);
  RUN_TEST(test_list_example_frame);
  RUN_TEST(test_list_budget_40_bytes);
  RUN_TEST(test_list_budget_header_digit_rollover);
  RUN_TEST(test_list_escaping);
  RUN_TEST(test_list_cyrillic_cut_on_utf8_boundary);
  RUN_TEST(test_list_too_long_first_name_still_n1);
  RUN_TEST(test_list_tail_and_bad_ranges);
  RUN_TEST(test_list_missing_name_gives_empty_field);
  RUN_TEST(test_list_frames_always_fit_255);
  RUN_TEST(test_flist_example_frame_and_ranges);
  RUN_TEST(test_flist_consistency_detects_errors);
  RUN_TEST(test_flist_budget_and_name_limit);
  RUN_TEST(test_flist_escaping_and_ranges);
  RUN_TEST(test_listid_increment_and_wrap);
  RUN_TEST(test_listid_lost_once_and_no_reuse);
  RUN_TEST(test_listid_truncated_flag);
  RUN_TEST(test_listid_body_and_full_state_order);
  RUN_TEST(test_state_matrix);
  RUN_TEST(test_args_list);
  RUN_TEST(test_args_flist);
  RUN_TEST(test_args_playfile_and_stale);
  RUN_TEST(test_check_order);
  RUN_TEST(test_playfile_kind);
  RUN_TEST(test_wrap_limits);
  return UNITY_END();
}
