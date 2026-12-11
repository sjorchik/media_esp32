// M11c2b. Чиста логіка PLAYFILE і версії протоколу (без Arduino/FreeRTOS, без носія):
//  - ListPage::checkPlayFile / errOf: матриця станів, порядок перевірок (стан → stale_list → діапазон), id = 0 ≠ «id немає»;
//  - еквівалентність checkPlayFile ≡ ListCodec::decide(Op::PlayFile) на сітці комбінацій;
//  - синтаксис через proto::parseListCmd (як у роутері): «+1», «0x», «,3,4», 0, 65536;
//  - Cmd::setArgs (id = 0 лишається «заданим»), ListCodec::playKind, приклади кадрів розд. 8;
//  - HELLO (M12b, proto 6): HELLO,5 → ReadyOnly (лише READY,1.2.0,6), HELLO,6 → Full; READY,1.2.0,6.
// Що тут НЕ покривається (потрібне залізо): SdSource::playFile (nav_.jump + playTrack, SCOPE/SHUF/REP, резюме NVS),
// SourceManager::handlePlayFile, UsbSource::playFile, Link::send, порядок TRACK/FOLDER/META/TIME/STATE на дроті.
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "config.h"
#include "core/commands.h"
#include "proto/cmd_args.h"
#include "proto/frame.h"
#include "proto/list_codec.h"
#include "proto/list_page.h"
#include "proto/proto_table.h"

using namespace proto;
using ListCodec::Ctx;
using ListCodec::Op;
using ListCodec::Verdict;

void setUp(void) {}
void tearDown(void) {}

static const SrcId kSrcs[] = {SrcId::Off, SrcId::BT, SrcId::SD, SrcId::USB};
static const PlayState kStates[] = {PlayState::Idle, PlayState::Scan, PlayState::Play, PlayState::Pause, PlayState::Stop};

static Ctx ctx(SrcId s, PlayState st, uint16_t id = 7, uint16_t tracks = 100, uint16_t folders = 5) { return Ctx{s, st, id, tracks, folders}; }

static void test_state_matrix() {
  for (SrcId s : kSrcs) {
    for (PlayState st : kStates) {
      const Verdict v = ListPage::checkPlayFile(ctx(s, st), 5, false, 0);
      const bool file = (s == SrcId::SD || s == SrcId::USB);
      Verdict want = Verdict::BadState;
      if (file && st == PlayState::Idle) want = Verdict::NoMedia;
      else if (file && st != PlayState::Scan) want = Verdict::Ok;
      TEST_ASSERT_TRUE(v == want);
    }
  }
}

static void test_range() {
  const Ctx c = ctx(SrcId::SD, PlayState::Play, 7, 100);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 1, false, 0) == Verdict::Ok);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 100, false, 0) == Verdict::Ok);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 101, false, 0) == Verdict::BadArg);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 65535, false, 0) == Verdict::BadArg);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 0, false, 0) == Verdict::BadArg);  // захист: роутер 0 не пропускає
}

static void test_stale_list_and_order() {
  const Ctx c = ctx(SrcId::USB, PlayState::Pause, 7, 100);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 57, true, 7) == Verdict::Ok);          // id збігається
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 57, true, 8) == Verdict::StaleList);   // чужий id
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 57, true, 0) == Verdict::StaleList);   // id = 0 — це «заданий id», а не «id немає»
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 57, false, 0) == Verdict::Ok);         // id не задано → перевірки id немає
  // розд. 4: PLAYFILE,<n поза списком>,<чужий id> → stale_list, а не bad_arg
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 5000, true, 8) == Verdict::StaleList);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 5000, true, 7) == Verdict::BadArg);    // id чинний → діапазон
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(c, 5000, false, 0) == Verdict::BadArg);
  // стан раніше за id: у scan / bt / off чужий id → bad_state, не stale_list
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(ctx(SrcId::SD, PlayState::Scan), 5, true, 99) == Verdict::BadState);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(ctx(SrcId::BT, PlayState::Play), 5, true, 99) == Verdict::BadState);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(ctx(SrcId::Off, PlayState::Idle), 5, true, 99) == Verdict::BadState);
  // idle (немає носія/mp3) → no_media раніше за id
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(ctx(SrcId::SD, PlayState::Idle), 5, true, 99) == Verdict::NoMedia);
  // порожній або втрачений список у дозволеному стані → no_media
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(ctx(SrcId::SD, PlayState::Stop, 7, 0), 1, false, 0) == Verdict::NoMedia);
  TEST_ASSERT_TRUE(ListPage::checkPlayFile(ctx(SrcId::SD, PlayState::Stop, 0, 100), 1, true, 0) == Verdict::NoMedia);
}

static void test_equivalent_to_decide() {
  const uint16_t ns[] = {1, 5, 10, 11, 65535};
  const int idModes[] = {-1, 0, 3, 4};  // -1 = id не задано
  const uint16_t listIds[] = {0, 3};
  const uint16_t trackSets[] = {0, 10};
  int combos = 0;
  for (SrcId s : kSrcs)
    for (PlayState st : kStates)
      for (uint16_t lid : listIds)
        for (uint16_t tr : trackSets)
          for (uint16_t n : ns)
            for (int im : idModes) {
              char a0[8], a1[16];
              snprintf(a0, sizeof a0, "%u", (unsigned)n);
              const char* argv[2] = {a0, a1};
              size_t argc = 1;
              if (im >= 0) { snprintf(a1, sizeof a1, "%d", im); argc = 2; }
              const Ctx c{s, st, lid, tr, 2};
              ListCodec::Args out;
              const Verdict d = ListCodec::decide(Op::PlayFile, argv, argc, false, c, parseU32, out);
              const Verdict p = ListPage::checkPlayFile(c, n, im >= 0, (uint16_t)(im >= 0 ? im : 0));
              TEST_ASSERT_TRUE(d == p);
              combos++;
            }
  TEST_ASSERT_EQUAL_INT(4 * 5 * 2 * 2 * 5 * 4, combos);
}

static bool route(const char* body, uint16_t& a, uint16_t& b, bool& has2) {  // як Router::dispatch для PLAYFILE
  static char buf[64];
  snprintf(buf, sizeof buf, "%s", body);
  Msg m;
  if (!splitBody(buf, m)) return false;
  const CmdDef* d = nullptr;
  for (size_t i = 0; i < kCmdCount; i++)
    if (!strcmp(kCmds[i].name, m.name)) d = &kCmds[i];
  if (!d) return false;
  if (m.tooMany || m.argc < d->minArgs || m.argc > d->maxArgs) return false;
  return parseListCmd(d->id, m, a, b, has2);
}

static void test_syntax_plus_hex_and_arity() {
  uint16_t a = 0, b = 0;
  bool h = false;
  const char* bad[] = {"PLAYFILE", "PLAYFILE,", "PLAYFILE,0", "PLAYFILE,+1", "PLAYFILE,0x1", "PLAYFILE,1,2,3", "PLAYFILE,65536",
                       "PLAYFILE,-1", "PLAYFILE,1 ", "PLAYFILE, 1", "PLAYFILE,1.5", "PLAYFILE,5,+1", "PLAYFILE,5,0x1", "PLAYFILE,5,65536",
                       "PLAYFILE,5,", "PLAYFILE,5,-1", "PLAYFILE,abc"};
  for (const char* s : bad) TEST_ASSERT_FALSE_MESSAGE(route(s, a, b, h), s);
  TEST_ASSERT_TRUE(route("PLAYFILE,57", a, b, h));
  TEST_ASSERT_EQUAL_UINT16(57, a);
  TEST_ASSERT_FALSE(h);
  TEST_ASSERT_TRUE(route("PLAYFILE,57,3", a, b, h));
  TEST_ASSERT_EQUAL_UINT16(57, a);
  TEST_ASSERT_EQUAL_UINT16(3, b);
  TEST_ASSERT_TRUE(h);
  TEST_ASSERT_TRUE(route("PLAYFILE,57,0", a, b, h));  // id = 0 — валідний і «заданий»
  TEST_ASSERT_EQUAL_UINT16(0, b);
  TEST_ASSERT_TRUE(h);
  TEST_ASSERT_TRUE(route("PLAYFILE,65535,65535", a, b, h));
  TEST_ASSERT_EQUAL_UINT16(65535, a);
  TEST_ASSERT_EQUAL_UINT16(65535, b);
}

static void test_cmd_keeps_zero_id() {
  Cmd c{CmdId::PlayFile, 0, Origin::Link};
  c.setArgs(57, 0, true);
  TEST_ASSERT_EQUAL_UINT16(57, c.u1());
  TEST_ASSERT_EQUAL_UINT16(0, c.u2());
  TEST_ASSERT_EQUAL_UINT8(1, c.hasArg2);
  c.setArgs(65535, 65535, true);  // значення > 32767 не псуються
  TEST_ASSERT_EQUAL_UINT16(65535, c.u1());
  TEST_ASSERT_EQUAL_UINT16(65535, c.u2());
  c.setArgs(57, 0, false);
  TEST_ASSERT_EQUAL_UINT8(0, c.hasArg2);
}

static void test_play_kind() {
  TEST_ASSERT_TRUE(ListCodec::playKind(57, 57) == ListCodec::PlayKind::Restart);
  TEST_ASSERT_TRUE(ListCodec::playKind(57, 56) == ListCodec::PlayKind::Start);
  TEST_ASSERT_TRUE(ListCodec::playKind(1, 65535) == ListCodec::PlayKind::Start);
}

static void test_err_codes_and_frames() {
  TEST_ASSERT_NULL(ListPage::errOf(Verdict::Ok));
  TEST_ASSERT_EQUAL_STRING("bad_state", ListPage::errOf(Verdict::BadState));
  TEST_ASSERT_EQUAL_STRING("no_media", ListPage::errOf(Verdict::NoMedia));
  TEST_ASSERT_EQUAL_STRING("stale_list", ListPage::errOf(Verdict::StaleList));
  TEST_ASSERT_EQUAL_STRING("bad_arg", ListPage::errOf(Verdict::BadArg));
  struct E { Verdict v; const char* frame; };
  const E ex[] = {{Verdict::BadState, "$ERR,bad_state,PLAYFILE*08\n"}, {Verdict::BadArg, "$ERR,bad_arg,PLAYFILE*0B\n"},
                  {Verdict::StaleList, "$ERR,stale_list,PLAYFILE*75\n"}};  // приклади розд. 8 контракту
  for (const E& e : ex) {
    char buf[kMaxFrame + 1];
    Arg a[] = {Arg::S(ListPage::errOf(e.v)), Arg::T(cmdName(CmdId::PlayFile))};
    const size_t len = encodeFrame(buf, sizeof buf, "ERR", a, 2);
    TEST_ASSERT_GREATER_THAN(0, (int)len);
    TEST_ASSERT_EQUAL_STRING(e.frame, buf);
  }
  // not_implemented: код лишається визначеним, але PLAYFILE його більше не віддає (жоден вердикт не веде до нього)
  TEST_ASSERT_EQUAL_STRING("not_implemented", errc::kNotImplemented);
  for (Verdict v : {Verdict::BadState, Verdict::NoMedia, Verdict::StaleList, Verdict::BadArg})
    TEST_ASSERT_TRUE(strcmp(ListPage::errOf(v), errc::kNotImplemented) != 0);
}

static void test_request_frames() {
  const struct { const char* body; const char* frame; } ex[] = {
      {"PLAYFILE,57", "$PLAYFILE,57*2C\n"}, {"PLAYFILE,57,3", "$PLAYFILE,57,3*33\n"}, {"HELLO,5", "$HELLO,5*5B\n"}, {"HELLO,6", "$HELLO,6*58\n"}};
  for (const auto& e : ex) {
    char buf[64];
    snprintf(buf, sizeof buf, "$%s*%02X\n", e.body, xorSum(e.body, strlen(e.body)));
    TEST_ASSERT_EQUAL_STRING(e.frame, buf);
  }
}

static void test_version_6() {
  TEST_ASSERT_EQUAL_INT(6, kProtoVer);
  TEST_ASSERT_EQUAL_STRING("1.2.0", FW_VERSION);
  char buf[kMaxFrame + 1];
  Arg a[] = {Arg::T(FW_VERSION), Arg::N(kProtoVer)};  // як Events::ready()
  TEST_ASSERT_GREATER_THAN(0, (int)encodeFrame(buf, sizeof buf, "READY", a, 2));
  const size_t n = strlen(buf);  // $ + BODY + *XX + LF
  char body[kMaxFrame + 1];
  memcpy(body, buf + 1, n - 5);
  body[n - 5] = 0;
  TEST_ASSERT_EQUAL_STRING("READY,1.2.0,6", body);
}

static void test_hello_policy_v6() {
  long v = 0;
  TEST_ASSERT_TRUE(helloVerdict("5", kProtoVer, v) == HelloVerdict::ReadyOnly);  // HELLO,5 → лише READY,1.2.0,6 (без стану й ERR)
  TEST_ASSERT_EQUAL_INT(5, (int)v);
  TEST_ASSERT_TRUE(helloVerdict("6", kProtoVer, v) == HelloVerdict::Full);       // HELLO,6 → READY + повний стан (з LISTID)
  TEST_ASSERT_EQUAL_INT(6, (int)v);
  for (const char* old : {"0", "1", "2", "3", "4", "7", "65535"}) TEST_ASSERT_TRUE(helloVerdict(old, kProtoVer, v) == HelloVerdict::ReadyOnly);
  for (const char* bad : {"", "abc", "-6", "+6", "6 ", "0x6", "6.0"}) TEST_ASSERT_TRUE(helloVerdict(bad, kProtoVer, v) == HelloVerdict::BadArg);
  TEST_ASSERT_TRUE(helloVerdict(nullptr, kProtoVer, v) == HelloVerdict::BadArg);
  // повний шлях: кадр → парсер тіла → вердикт, як у Router::dispatch
  char body[16];
  snprintf(body, sizeof body, "HELLO,5");
  Msg m;
  TEST_ASSERT_TRUE(splitBody(body, m));
  TEST_ASSERT_TRUE(helloVerdict(m.args[0], kProtoVer, v) == HelloVerdict::ReadyOnly);
  snprintf(body, sizeof body, "HELLO,6");
  TEST_ASSERT_TRUE(splitBody(body, m));
  TEST_ASSERT_TRUE(helloVerdict(m.args[0], kProtoVer, v) == HelloVerdict::Full);
}

static void test_cmd_table_v5() {
  const CmdDef* d = nullptr;
  for (size_t i = 0; i < kCmdCount; i++)
    if (!strcmp(kCmds[i].name, "PLAYFILE")) d = &kCmds[i];
  TEST_ASSERT_NOT_NULL(d);
  TEST_ASSERT_EQUAL_INT(1, d->minArgs);
  TEST_ASSERT_EQUAL_INT(2, d->maxArgs);
  TEST_ASSERT_TRUE(d->id == CmdId::PlayFile);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_state_matrix);
  RUN_TEST(test_range);
  RUN_TEST(test_stale_list_and_order);
  RUN_TEST(test_equivalent_to_decide);
  RUN_TEST(test_syntax_plus_hex_and_arity);
  RUN_TEST(test_cmd_keeps_zero_id);
  RUN_TEST(test_play_kind);
  RUN_TEST(test_err_codes_and_frames);
  RUN_TEST(test_request_frames);
  RUN_TEST(test_version_6);
  RUN_TEST(test_hello_policy_v6);
  RUN_TEST(test_cmd_table_v5);
  return UNITY_END();
}

