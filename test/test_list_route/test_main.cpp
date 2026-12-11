// M11c1: протокол і маршрутизація LIST / FLIST / PLAYFILE без нової поведінки (M11c1: proto_ver лишався 4; з M11c2b = 5).
// router.cpp у native-збірку не входить (FreeRTOS), тому тут перевіряється все, що з нього винесено в чисті функції:
//   таблиця kCmds, константи, Cmd (розмір, arg2 до 65535), proto::parseListCmd/parseU32 (ті самі функції, що викликає роутер),
//   перехресна перевірка екранування list_codec.h із справжнім кодом кадрів (frame.cpp), ISource::playFile за замовчуванням.
// Функція route() нижче повторює кроки Router::dispatch 1:1: splitBody -> пошук у kCmds -> tooMany/арність -> parseListCmd.
#include <stdio.h>
#include <string.h>

#include <type_traits>

#include <unity.h>

#include "config.h"
#include "core/commands.h"
#include "core/types.h"
#include "proto/cmd_args.h"
#include "proto/frame.h"
#include "proto/list_codec.h"
#include "proto/proto_table.h"
#include "sources/isource.h"

void setUp() {}
void tearDown() {}

// ---------- Допоміжне: імітація Router::dispatch для LIST/FLIST/PLAYFILE ----------
struct Routed {
  bool known;   // імʼя є в kCmds
  bool ok;      // пройшло арність і parseListCmd (інакше роутер шле ERR,bad_arg,<імʼя>)
  const proto::CmdDef* d;
  uint16_t a, b;
  bool has2;
};

static Routed route(const char* body) {
  char buf[300];
  strncpy(buf, body, sizeof buf - 1);
  buf[sizeof buf - 1] = 0;
  Routed r{false, false, nullptr, 0, 0, false};
  proto::Msg m;
  if (!proto::splitBody(buf, m)) return r;
  for (size_t i = 0; i < proto::kCmdCount; i++)
    if (!strcmp(proto::kCmds[i].name, m.name)) { r.d = &proto::kCmds[i]; break; }
  if (!r.d) return r;
  r.known = true;
  if (m.tooMany || m.argc < r.d->minArgs || m.argc > r.d->maxArgs) return r;
  r.ok = proto::parseListCmd(r.d->id, m, r.a, r.b, r.has2);
  return r;
}

#define EXPECT_BAD(body) TEST_ASSERT_FALSE_MESSAGE(route(body).ok, "очікувався bad_arg: " body)
#define EXPECT_OK(body) TEST_ASSERT_TRUE_MESSAGE(route(body).ok, "очікувався Ok: " body)

static const proto::CmdDef* findCmd(const char* name) {
  for (size_t i = 0; i < proto::kCmdCount; i++)
    if (!strcmp(proto::kCmds[i].name, name)) return &proto::kCmds[i];
  return nullptr;
}

// ---------- Таблиця й константи ----------
static void test_kcmds_arity() {
  const proto::CmdDef* l = findCmd("LIST");
  const proto::CmdDef* f = findCmd("FLIST");
  const proto::CmdDef* p = findCmd("PLAYFILE");
  TEST_ASSERT_TRUE(l && f && p);
  TEST_ASSERT_EQUAL_INT(2, l->minArgs);
  TEST_ASSERT_EQUAL_INT(2, l->maxArgs);
  TEST_ASSERT_EQUAL_INT(2, f->minArgs);
  TEST_ASSERT_EQUAL_INT(2, f->maxArgs);
  TEST_ASSERT_EQUAL_INT(1, p->minArgs);
  TEST_ASSERT_EQUAL_INT(2, p->maxArgs);
  TEST_ASSERT_TRUE(l->id == proto::CmdId::List);
  TEST_ASSERT_TRUE(f->id == proto::CmdId::FList);
  TEST_ASSERT_TRUE(p->id == proto::CmdId::PlayFile);
  TEST_ASSERT_EQUAL_STRING("FLIST", proto::cmdName(proto::CmdId::FList));
  TEST_ASSERT_EQUAL_STRING("LIST", proto::cmdName(proto::CmdId::List));
  TEST_ASSERT_EQUAL_STRING("PLAYFILE", proto::cmdName(proto::CmdId::PlayFile));
}

static void test_kcmds_rest_unchanged_and_unique() {
  TEST_ASSERT_EQUAL_UINT32(22, proto::kCmdCount);  // було 21 + FLIST
  for (size_t i = 0; i < proto::kCmdCount; i++)
    for (size_t j = i + 1; j < proto::kCmdCount; j++) {
      TEST_ASSERT_TRUE(strcmp(proto::kCmds[i].name, proto::kCmds[j].name) != 0);
      TEST_ASSERT_TRUE(proto::kCmds[i].id != proto::kCmds[j].id);
    }
  const struct { const char* n; int mn, mx; } keep[] = {{"HELLO", 1, 1}, {"GET", 0, 0}, {"SRC", 1, 1}, {"SHUF", 1, 1}, {"REP", 1, 1},
                                                          {"HB", 1, 1}, {"LVL", 2, 2}, {"BTPAIR", 0, 0}, {"SCOPE", 1, 1}, {"AUTOSTART", 1, 1}};
  for (const auto& k : keep) {
    const proto::CmdDef* d = findCmd(k.n);
    TEST_ASSERT_TRUE_MESSAGE(d != nullptr, k.n);
    TEST_ASSERT_EQUAL_INT(k.mn, d->minArgs);
    TEST_ASSERT_EQUAL_INT(k.mx, d->maxArgs);
  }
  TEST_ASSERT_TRUE(findCmd("DBG") == nullptr);
}

static void test_constants_and_rescodes() {
  TEST_ASSERT_EQUAL_STRING("LISTID", proto::ev::kListId);
  TEST_ASSERT_EQUAL_STRING("LIST", proto::ev::kList);
  TEST_ASSERT_EQUAL_STRING("FLIST", proto::ev::kFlist);
  TEST_ASSERT_EQUAL_STRING("stale_list", proto::errc::kStaleList);
  TEST_ASSERT_EQUAL_STRING("stale_list", resCode(Res::StaleList));
  // наявні коди не змінились, нове значення додано в кінець
  TEST_ASSERT_EQUAL_STRING("bad_state", resCode(Res::BadState));
  TEST_ASSERT_EQUAL_STRING("bad_arg", resCode(Res::BadArg));
  TEST_ASSERT_EQUAL_STRING("no_media", resCode(Res::NoMedia));
  TEST_ASSERT_EQUAL_STRING("not_implemented", resCode(Res::NotImpl));
  TEST_ASSERT_EQUAL_STRING("read_fail", resCode(Res::ReadFail));
  TEST_ASSERT_EQUAL_STRING("decode_fail", resCode(Res::DecodeFail));
  TEST_ASSERT_EQUAL_STRING("bt_fail", resCode(Res::BtFail));
  TEST_ASSERT_EQUAL_STRING("", resCode(Res::Ok));
  TEST_ASSERT_EQUAL_INT(7, (int)Res::BtFail);
  TEST_ASSERT_EQUAL_INT(8, (int)Res::StaleList);
  TEST_ASSERT_EQUAL_INT(6, kProtoVer);  // M12b: proto_ver 5 → 6 (M11c2b: 4 → 5)
}

// ---------- Cmd: розмір, арність конструктора, arg2 ----------
struct OldCmd {  // розкладка Cmd до M11c1 (commands.h з дампа)
  proto::CmdId id;
  int16_t arg;
  Origin origin;
};
static_assert(sizeof(OldCmd) == 6, "до M11c1 sizeof(Cmd) = 6, не 4: після id йде байт вирівнювання, після origin — ще один");
static_assert(sizeof(Cmd) == 8, "після M11c1 sizeof(Cmd) = 8");
static_assert(kCmdQueueDepth * (sizeof(Cmd) - sizeof(OldCmd)) == 32, "+32 Б на чергу з 16 команд");
static_assert(kCmdQueueDepth * (sizeof(Cmd) - sizeof(OldCmd)) <= 48, "бюджет c1: ≤ 48 Б");
static_assert(std::is_trivially_copyable<Cmd>::value, "xQueueSend копіює Cmd побайтно");

static void test_cmd_layout_and_ctor() {
  Cmd a{proto::CmdId::Src, 2, Origin::Link};  // чинна форма
  TEST_ASSERT_EQUAL_INT(2, a.arg);
  TEST_ASSERT_EQUAL_INT(0, a.arg2);
  TEST_ASSERT_EQUAL_INT(0, a.hasArg2);
  TEST_ASSERT_TRUE(a.origin == Origin::Link);
  Cmd b{proto::CmdId::DbgMedia, 3, Origin::Console};
  TEST_ASSERT_TRUE(b.origin == Origin::Console);
  Cmd c{proto::CmdId::Get};  // скорочена форма, як було в агрегаті
  TEST_ASSERT_EQUAL_INT(0, c.arg);
  TEST_ASSERT_TRUE(c.origin == Origin::Link);
  Cmd z{};
  TEST_ASSERT_EQUAL_INT(0, z.arg);
  TEST_ASSERT_EQUAL_INT(0, z.arg2);
  TEST_ASSERT_EQUAL_INT(0, z.hasArg2);
}

static void test_cmd_arg2_65535_roundtrip() {
  Routed r = route("PLAYFILE,65535,65535");
  TEST_ASSERT_TRUE(r.ok);
  Cmd c{proto::CmdId::PlayFile, 0, Origin::Link};
  c.setArgs(r.a, r.b, r.has2);
  Cmd copy;  // як у черзі FreeRTOS: побайтове копіювання
  memcpy(&copy, &c, sizeof c);
  TEST_ASSERT_EQUAL_UINT16(65535, copy.u1());
  TEST_ASSERT_EQUAL_UINT16(65535, copy.u2());
  TEST_ASSERT_EQUAL_INT(1, copy.hasArg2);

  r = route("LIST,65535,32");
  TEST_ASSERT_TRUE(r.ok);
  c.setArgs(r.a, r.b, r.has2);
  TEST_ASSERT_EQUAL_UINT16(65535, c.u1());
  TEST_ASSERT_EQUAL_UINT16(32, c.u2());
  TEST_ASSERT_EQUAL_INT(1, c.hasArg2);

  // «id не задано» і «id = 0» розрізняються
  r = route("PLAYFILE,57");
  TEST_ASSERT_TRUE(r.ok && !r.has2);
  c.setArgs(r.a, r.b, r.has2);
  TEST_ASSERT_EQUAL_UINT16(57, c.u1());
  TEST_ASSERT_EQUAL_INT(0, c.hasArg2);
  r = route("PLAYFILE,57,0");
  TEST_ASSERT_TRUE(r.ok && r.has2);
  c.setArgs(r.a, r.b, r.has2);
  TEST_ASSERT_EQUAL_UINT16(0, c.u2());
  TEST_ASSERT_EQUAL_INT(1, c.hasArg2);

  // значення, що не влізають у int16_t зі знаком: 32768, 40000
  c.setArgs(32768, 40000, true);
  TEST_ASSERT_EQUAL_UINT16(32768, c.u1());
  TEST_ASSERT_EQUAL_UINT16(40000, c.u2());
}

// ---------- Розбір: валідні й усі bad_arg з розд. 4 ----------
static void test_route_valid() {
  Routed r = route("LIST,1,16");
  TEST_ASSERT_TRUE(r.ok && r.a == 1 && r.b == 16 && r.has2);
  r = route("LIST,1201,32");
  TEST_ASSERT_TRUE(r.ok && r.a == 1201 && r.b == 32);
  r = route("FLIST,1,8");
  TEST_ASSERT_TRUE(r.ok && r.a == 1 && r.b == 8 && r.has2);
  r = route("FLIST,65535,1");
  TEST_ASSERT_TRUE(r.ok && r.a == 65535 && r.b == 1);
  r = route("PLAYFILE,57");
  TEST_ASSERT_TRUE(r.ok && r.a == 57 && !r.has2);
  r = route("PLAYFILE,57,3");
  TEST_ASSERT_TRUE(r.ok && r.a == 57 && r.b == 3 && r.has2);
  r = route("PLAYFILE,1,65535");
  TEST_ASSERT_TRUE(r.ok && r.a == 1 && r.b == 65535);
}

static void test_route_bad_arg_table() {
  // розд. 4: приклади з контракту
  EXPECT_BAD("LIST,1");
  EXPECT_BAD("LIST,0,5");
  EXPECT_BAD("LIST,1,33");
  EXPECT_BAD("PLAYFILE,0");
  EXPECT_BAD("PLAYFILE,+1");
  EXPECT_BAD("PLAYFILE,1,2,3");
  // арність
  EXPECT_BAD("LIST");
  EXPECT_BAD("FLIST");
  EXPECT_BAD("PLAYFILE");
  EXPECT_BAD("FLIST,1");
  EXPECT_BAD("LIST,1,2,3");
  EXPECT_BAD("FLIST,1,2,3");
  EXPECT_BAD("LIST,1,2,3,4,5,6,7,8,9");        // tooMany (9 аргументів)
  EXPECT_BAD("PLAYFILE,1,2,3,4,5,6,7,8,9");
  // діапазони
  EXPECT_BAD("LIST,1,0");
  EXPECT_BAD("FLIST,0,5");
  EXPECT_BAD("FLIST,1,33");
  EXPECT_BAD("FLIST,1,0");
  EXPECT_BAD("LIST,65536,1");
  EXPECT_BAD("FLIST,65536,1");
  EXPECT_BAD("PLAYFILE,65536");
  EXPECT_BAD("PLAYFILE,1,65536");
  EXPECT_BAD("PLAYFILE,100000");
  EXPECT_BAD("PLAYFILE,100001");
  // не числа
  EXPECT_BAD("LIST,,5");
  EXPECT_BAD("LIST,1,");
  EXPECT_BAD("PLAYFILE,");
  EXPECT_BAD("PLAYFILE,1,");
  EXPECT_BAD("PLAYFILE,1,x");
  EXPECT_BAD("PLAYFILE,x");
  EXPECT_BAD("LIST,1.5,1");
  EXPECT_BAD("LIST,1,5.0");
  EXPECT_BAD("FLIST,a,b");
}

// ---------- Строгий розбір (рішення 6): справжня parseUInt через parseU32 ----------
static void test_strict_parse_cases() {
  uint32_t v = 77;
  // відхиляється
  TEST_ASSERT_FALSE(proto::parseU32("+1", v));
  TEST_ASSERT_FALSE(proto::parseU32("-1", v));
  TEST_ASSERT_FALSE(proto::parseU32("0x1", v));
  TEST_ASSERT_FALSE(proto::parseU32(" 1", v));
  TEST_ASSERT_FALSE(proto::parseU32("1 ", v));
  TEST_ASSERT_FALSE(proto::parseU32("", v));
  TEST_ASSERT_FALSE(proto::parseU32(nullptr, v));
  TEST_ASSERT_FALSE(proto::parseU32("1.5", v));
  TEST_ASSERT_FALSE(proto::parseU32("100001", v));                  // межа parseUInt
  TEST_ASSERT_FALSE(proto::parseU32("99999999999999999999", v));    // дуже довге
  TEST_ASSERT_FALSE(proto::parseU32("4294967296", v));
  // приймається (фіксуємо фактичну поведінку наявної функції)
  TEST_ASSERT_TRUE(proto::parseU32("0", v));
  TEST_ASSERT_EQUAL_UINT32(0, v);
  TEST_ASSERT_TRUE(proto::parseU32("65535", v));
  TEST_ASSERT_EQUAL_UINT32(65535, v);
  TEST_ASSERT_TRUE(proto::parseU32("65536", v));  // parseUInt приймає ≤100000; відсікає діапазон parseArgs (див. test_route_bad_arg_table)
  TEST_ASSERT_EQUAL_UINT32(65536, v);
  TEST_ASSERT_TRUE(proto::parseU32("100000", v));
  TEST_ASSERT_EQUAL_UINT32(100000, v);
  // «01»: parseUInt не забороняє провідні нулі, тож 01 = 1 (так само для SHUF,01 / SCOPE,01 / HELLO,04)
  TEST_ASSERT_TRUE(proto::parseU32("01", v));
  TEST_ASSERT_EQUAL_UINT32(1, v);
  TEST_ASSERT_TRUE(proto::parseU32("0005", v));
  TEST_ASSERT_EQUAL_UINT32(5, v);
  TEST_ASSERT_TRUE(proto::parseU32("00", v));
  TEST_ASSERT_EQUAL_UINT32(0, v);
}

static void test_strict_parse_in_commands() {
  EXPECT_BAD("LIST,+1,5");
  EXPECT_BAD("LIST,1,+5");
  EXPECT_BAD("LIST,-1,1");
  EXPECT_BAD("LIST,1,-1");
  EXPECT_BAD("LIST,0x1,1");
  EXPECT_BAD("LIST, 1,1");
  EXPECT_BAD("LIST,1 ,1");
  EXPECT_BAD("LIST,1, 1");
  EXPECT_BAD("FLIST,1,1 ");
  EXPECT_BAD("PLAYFILE, 1");
  EXPECT_BAD("PLAYFILE,1 ");
  EXPECT_BAD("PLAYFILE,1, 2");
  EXPECT_BAD("PLAYFILE,1,-1");
  EXPECT_BAD("PLAYFILE,1,0x1");
  EXPECT_BAD("LIST,99999999999999999999,1");
  EXPECT_BAD("LIST,1,99999999999999999999");
  EXPECT_BAD("PLAYFILE,1,99999999999999999999");
  // провідні нулі проходять так само, як у наявній parseUInt; значення — як без нулів
  Routed r = route("LIST,01,05");
  TEST_ASSERT_TRUE(r.ok && r.a == 1 && r.b == 5);
  r = route("PLAYFILE,01");
  TEST_ASSERT_TRUE(r.ok && r.a == 1 && !r.has2);
  r = route("PLAYFILE,007,0003");
  TEST_ASSERT_TRUE(r.ok && r.a == 7 && r.b == 3 && r.has2);
  EXPECT_BAD("PLAYFILE,00");   // 0 < 1
  EXPECT_BAD("LIST,00,1");
  EXPECT_BAD("LIST,1,000");
}

static void test_parseListCmd_rejects_other_ids() {
  char b1[] = "SRC,sd";
  proto::Msg m;
  TEST_ASSERT_TRUE(proto::splitBody(b1, m));
  uint16_t a = 0, b = 0;
  bool h = false;
  TEST_ASSERT_FALSE(proto::parseListCmd(proto::CmdId::Src, m, a, b, h));
  TEST_ASSERT_FALSE(proto::parseListCmd(proto::CmdId::Get, m, a, b, h));
}

// ---------- Перехресний тест екранування (рішення 5): list_codec.h ↔ справжній frame.cpp ----------
// 1) кадр wrapBody(buildList/buildFolderList) проходить справжній FrameParser (сума, межі), поля розкодовуються справжньою
//    percentDecode у ті самі імена; 2) для сторінок ≤5 імен кадр байт-у-байт збігається з proto::encodeFrame (Arg::S).
// Розбір полів: BODY ділиться по комах вручну, бо proto::splitBody має ліміт kMaxArgs = 8, а сторінка LIST може мати до 32 імен.
struct Captured {
  char body[proto::kMaxStore + 1];
  int n;
};
static void onFrame(char* body, size_t, void* ctx) {
  Captured* c = (Captured*)ctx;
  strncpy(c->body, body, sizeof c->body - 1);
  c->body[sizeof c->body - 1] = 0;
  c->n++;
}

// Розбиває BODY на поля по комах і розкодовує кожне справжньою proto::percentDecode. Повертає кількість полів.
static size_t splitFields(char* body, char** f, size_t cap) {
  size_t n = 0;
  char* p = body;
  while (n < cap) {
    f[n++] = p;
    char* c = strchr(p, ',');
    if (!c) break;
    *c = 0;
    p = c + 1;
  }
  for (size_t i = 0; i < n; i++) proto::percentDecode(f[i]);
  return n;
}

// Незалежна еталонна різка: не більше max байтів по межі UTF-8-символу (імена в тесті — коректний UTF-8).
static void refCut(const char* s, size_t max, char* out) {
  size_t n = strlen(s);
  if (n > max) {
    n = max;
    while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
  }
  memcpy(out, s, n);
  out[n] = 0;
}

struct NameSet {
  const char* const* names;
  uint16_t n;
  bool trackName(uint16_t num, char* out, size_t cap) const {
    if (num < 1 || num > n) return false;
    strncpy(out, names[num - 1], cap - 1);
    out[cap - 1] = 0;
    return true;
  }
};

static void expectParsedFrame(const char* frame, size_t flen, Captured& cap) {
  proto::FrameParser fp(onFrame, &cap);
  cap.n = 0;
  fp.feed((const uint8_t*)frame, flen);
  TEST_ASSERT_EQUAL_INT(1, (int)fp.good());
  TEST_ASSERT_EQUAL_INT(0, (int)fp.bad());
  TEST_ASSERT_EQUAL_INT(1, cap.n);
}

static void test_cross_escape_list() {
  char longA[200], long2[200], long3[200], long4[200], boundary[200];
  size_t p = 0;
  longA[p++] = 'a';
  for (int i = 0; i < 60; i++) { longA[p++] = (char)0xD0; longA[p++] = (char)0xB6; }  // 'a' + 60 × «ж»: 121 Б -> 95 Б
  longA[p] = 0;
  p = 0;
  for (int i = 0; i < 100; i++) { long2[p++] = (char)0xD0; long2[p++] = (char)0xB1; }  // 100 × «б» = 200 Б -> рівно 96 Б
  long2[p] = 0;
  p = 0;
  long3[p++] = 'a';
  long3[p++] = 'b';
  for (int i = 0; i < 40; i++) { long3[p++] = (char)0xE2; long3[p++] = (char)0x82; long3[p++] = (char)0xAC; }  // 'ab' + 40 × «€» (3 Б): 122 Б -> 95 Б
  long3[p] = 0;
  p = 0;
  for (int i = 0; i < 3; i++) long4[p++] = 'c';
  for (int i = 0; i < 30; i++) { long4[p++] = (char)0xF0; long4[p++] = (char)0x9F; long4[p++] = (char)0x98; long4[p++] = (char)0x80; }  // 4-байтові: 123 Б -> 95 Б
  long4[p] = 0;
  p = 0;
  for (int i = 0; i < 47; i++) { boundary[p++] = (char)0xD0; boundary[p++] = (char)0xB6; }  // 94 Б
  boundary[p++] = ',';
  boundary[p++] = 'x';
  boundary[p++] = 'y';  // 97 Б: «y» не влазить, межа 96 Б проходить усередині/поруч із escape
  boundary[p] = 0;

  const char* names[] = {"Привіт", "Song , one", "100%", "50%41", "x*y", "$z", "a\x01\x1f z", "l1\nl2", "l1\r\nl2", "tab\there",
                         "", "Тест,%*$ мішанина", "\xE2\x82\xAC" "uro", "\xF0\x9F\x98\x80 smile", "%ZZ", "%", "%2C", "100% кирилиця, кома",
                         longA, long2, long3, long4, boundary, "Track 04"};
  const uint16_t total = (uint16_t)(sizeof names / sizeof names[0]);
  NameSet ns{names, total};

  uint16_t first = 1;
  int pages = 0;
  while (first <= total) {
    char buf[ListCodec::kBufCap], fr[ListCodec::kFrameBufCap];
    ListCodec::Built b = ListCodec::buildList(buf, sizeof buf, 7, first, 5, total, ns);
    TEST_ASSERT_TRUE(b.n >= 1 && b.n <= 5);
    size_t fl = ListCodec::wrapBody(buf, b.len, fr, sizeof fr);
    TEST_ASSERT_TRUE(fl > 0 && fl <= ListCodec::kFrameMax);

    Captured cap;
    expectParsedFrame(fr, fl, cap);
    char* f[40];
    size_t nf = splitFields(cap.body, f, 40);
    TEST_ASSERT_EQUAL_INT(4 + b.n, (int)nf);
    TEST_ASSERT_EQUAL_STRING("LIST", f[0]);
    TEST_ASSERT_EQUAL_STRING("7", f[1]);
    char tmp[16];
    snprintf(tmp, sizeof tmp, "%u", (unsigned)first);
    TEST_ASSERT_EQUAL_STRING(tmp, f[2]);
    snprintf(tmp, sizeof tmp, "%u", (unsigned)b.n);
    TEST_ASSERT_EQUAL_STRING(tmp, f[3]);

    // байт-у-байт із справжнім кодувальником кадрів
    proto::Arg args[8];
    char exp[5][200];
    args[0] = proto::Arg::N(7);
    args[1] = proto::Arg::N(first);
    args[2] = proto::Arg::N(b.n);
    for (uint16_t i = 0; i < b.n; i++) {
      refCut(names[first - 1 + i], ListCodec::kTrackNameMax, exp[i]);
      args[3 + i] = proto::Arg::S(exp[i]);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(exp[i], f[4 + i], names[first - 1 + i]);  // розкодовано у те саме (обрізане по межі UTF-8) імʼя
    }
    char ef[proto::kMaxFrame + 1];
    size_t el = proto::encodeFrame(ef, sizeof ef, "LIST", args, 3 + b.n);
    TEST_ASSERT_EQUAL_UINT32(fl, el);
    TEST_ASSERT_TRUE_MESSAGE(memcmp(ef, fr, fl) == 0, "кадр wrapBody != encodeFrame");
    first = (uint16_t)(first + b.n);
    pages++;
  }
  TEST_ASSERT_TRUE(pages >= 5);
}

struct FolderSet {
  struct F { uint8_t depth; uint16_t first, count; const char* name; };  // M12b: depth першим полем
  const F* f;
  uint16_t n;
  bool folder(uint16_t k, uint8_t& dp, uint16_t& ft, uint16_t& cnt, char* name, size_t cap) const {
    if (k < 1 || k > n) return false;
    dp = f[k - 1].depth;
    ft = f[k - 1].first;
    cnt = f[k - 1].count;
    strncpy(name, f[k - 1].name, cap - 1);
    name[cap - 1] = 0;
    return true;
  }
};

static void test_cross_escape_flist() {
  char longName[200];
  size_t p = 0;
  longName[p++] = 'a';
  for (int i = 0; i < 40; i++) { longName[p++] = (char)0xD0; longName[p++] = (char)0xBF; }  // 81 Б -> 47 Б (межа 48 Б усередині символу)
  longName[p] = 0;
  const FolderSet::F fs[] = {{0, 1, 12, "/"},           {1, 13, 40, "Rock, 100%"}, {2, 53, 1183, "Привіт"}, {15, 1236, 3, "a*b$c"},
                             {3, 1239, 9, "l1\nl2\x01"}, {1, 1248, 7, longName},    {7, 1255, 1, ""},        {0, 1256, 2, "%2C,%"}};
  const uint16_t nf = (uint16_t)(sizeof fs / sizeof fs[0]);
  FolderSet ff{fs, nf};

  uint16_t first = 1;
  while (first <= nf) {
    char buf[ListCodec::kBufCap], fr[ListCodec::kFrameBufCap];
    ListCodec::Built b = ListCodec::buildFolderList(buf, sizeof buf, 9, first, 1, nf, ff);  // 1 папка = 7 аргументів ≤ 8 (ліміт encodeFrame)
    TEST_ASSERT_EQUAL_UINT16(1, b.n);
    size_t fl = ListCodec::wrapBody(buf, b.len, fr, sizeof fr);
    TEST_ASSERT_TRUE(fl > 0 && fl <= ListCodec::kFrameMax);
    Captured cap;
    expectParsedFrame(fr, fl, cap);
    char* f[20];
    size_t n = splitFields(cap.body, f, 20);
    TEST_ASSERT_EQUAL_INT(8, (int)n);                          // FLIST,id,перший,n,глибина,трек,кількість,імʼя
    TEST_ASSERT_EQUAL_STRING("FLIST", f[0]);
    char exp[100], t0[16], t1[16], t2[16];
    refCut(fs[first - 1].name, ListCodec::kFolderNameMax, exp);
    snprintf(t0, sizeof t0, "%u", (unsigned)fs[first - 1].depth);
    snprintf(t1, sizeof t1, "%u", (unsigned)fs[first - 1].first);
    snprintf(t2, sizeof t2, "%u", (unsigned)fs[first - 1].count);
    TEST_ASSERT_EQUAL_STRING(t0, f[4]);
    TEST_ASSERT_EQUAL_STRING(t1, f[5]);
    TEST_ASSERT_EQUAL_STRING(t2, f[6]);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(exp, f[7], fs[first - 1].name);

    proto::Arg args[8] = {proto::Arg::N(9), proto::Arg::N(first), proto::Arg::N(1), proto::Arg::N(fs[first - 1].depth),
                          proto::Arg::N(fs[first - 1].first), proto::Arg::N(fs[first - 1].count), proto::Arg::S(exp), proto::Arg::N(0)};
    char ef[proto::kMaxFrame + 1];
    size_t el = proto::encodeFrame(ef, sizeof ef, "FLIST", args, 7);
    TEST_ASSERT_EQUAL_UINT32(fl, el);
    TEST_ASSERT_TRUE_MESSAGE(memcmp(ef, fr, fl) == 0, "кадр wrapBody != encodeFrame (FLIST)");
    first++;
  }
}

static void test_cross_escape_long_page_decodes() {
  // сторінка з 32 коротких імен: справжній FrameParser приймає кадр, percentDecode розкодовує кожне поле (≥ 9 полів, більше за kMaxArgs)
  const char* names[40];
  for (int i = 0; i < 40; i++) names[i] = (i % 3 == 0) ? "a,b" : (i % 3 == 1) ? "Привіт" : "x%y";
  NameSet ns{names, 40};
  char buf[ListCodec::kBufCap], fr[ListCodec::kFrameBufCap];
  ListCodec::Built b = ListCodec::buildList(buf, sizeof buf, 65535, 1, 32, 40, ns);
  TEST_ASSERT_TRUE(b.n >= 9);
  size_t fl = ListCodec::wrapBody(buf, b.len, fr, sizeof fr);
  TEST_ASSERT_TRUE(fl > 0);
  Captured cap;
  expectParsedFrame(fr, fl, cap);
  char* f[48];
  size_t nf = splitFields(cap.body, f, 48);
  TEST_ASSERT_EQUAL_INT(4 + b.n, (int)nf);
  for (uint16_t i = 0; i < b.n; i++) TEST_ASSERT_EQUAL_STRING(names[i], f[4 + i]);
}

// ---------- ISource::playFile за замовчуванням ----------
struct StubSource : ISource {
  SrcId id() const override { return SrcId::SD; }
  bool begin() override { return true; }
  Res activate() override { return Res::Ok; }
  void deactivate() override {}
  Res play() override { return Res::Ok; }
  Res pause() override { return Res::Ok; }
  Res stop() override { return Res::Ok; }
  Res next() override { return Res::Ok; }
  Res prev() override { return Res::Ok; }
  Res fnext() override { return Res::Ok; }
  Res fprev() override { return Res::Ok; }
  void setRepeat(uint8_t) override {}
  void setShuffle(bool) override {}
  SourceStatus status() const override { return SourceStatus{PlayState::Stop, 0, 0}; }
  void loop(uint32_t) override {}
  void emitInfo() override {}
};

static void test_isource_playfile_default() {
  StubSource s;
  ISource* i = &s;
  TEST_ASSERT_EQUAL_INT((int)Res::BadState, (int)i->playFile(1));
  TEST_ASSERT_EQUAL_INT((int)Res::BadState, (int)i->playFile(65535));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_kcmds_arity);
  RUN_TEST(test_kcmds_rest_unchanged_and_unique);
  RUN_TEST(test_constants_and_rescodes);
  RUN_TEST(test_cmd_layout_and_ctor);
  RUN_TEST(test_cmd_arg2_65535_roundtrip);
  RUN_TEST(test_route_valid);
  RUN_TEST(test_route_bad_arg_table);
  RUN_TEST(test_strict_parse_cases);
  RUN_TEST(test_strict_parse_in_commands);
  RUN_TEST(test_parseListCmd_rejects_other_ids);
  RUN_TEST(test_cross_escape_list);
  RUN_TEST(test_cross_escape_flist);
  RUN_TEST(test_cross_escape_long_page_decodes);
  RUN_TEST(test_isource_playfile_default);
  return UNITY_END();
}

