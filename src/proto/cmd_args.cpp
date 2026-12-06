#include "proto/cmd_args.h"

#include <string.h>

#include "audio/level.h"
#include "config.h"
#include "proto/list_codec.h"

namespace proto {

namespace {
// Контракт фіксує 3 слоти; зміна кількості = нова proto_ver.
static_assert(level::kSlots == 3, "LVL у контракті: bt|sd|usb");
constexpr const char* kSlotNames[level::kSlots] = {"bt", "sd", "usb"};  // порядок = level::Slot
}  // namespace

bool parseUInt(const char* s, long& v) {
  if (!s || !*s) return false;
  v = 0;
  for (const char* p = s; *p; p++) {
    if (*p < '0' || *p > '9') return false;
    v = v * 10 + (*p - '0');
    if (v > 100000) return false;  // захист від переповнення: усі валідні аргументи далеко менші
  }
  return true;
}

bool parseSInt(const char* s, long& v) {
  if (!s) return false;
  const bool neg = (*s == '-');
  long a = 0;
  if (!parseUInt(neg ? s + 1 : s, a)) return false;  // "-", "--1", "+1", " 1" → false
  v = neg ? -a : a;
  return true;
}

bool parseU32(const char* s, uint32_t& v) {
  long x = 0;
  if (!parseUInt(s, x)) return false;  // порожнє, нечислове, «+1», «-1», «0x1», « 1», «1 », >100000 → false
  v = (uint32_t)x;                     // parseUInt дає лише 0..100000, тож без втрат
  return true;
}

bool parseListCmd(CmdId id, const Msg& m, uint16_t& a, uint16_t& b, bool& has2) {
  ListCodec::Op op;
  switch (id) {
    case CmdId::List: op = ListCodec::Op::List; break;
    case CmdId::FList: op = ListCodec::Op::FList; break;
    case CmdId::PlayFile: op = ListCodec::Op::PlayFile; break;
    default: return false;
  }
  ListCodec::Args r;
  const char* const* argv = m.args;
  if (ListCodec::parseArgs(op, argv, m.argc, m.tooMany, r, parseU32) != ListCodec::Verdict::Ok) return false;
  a = r.a;
  b = r.b;
  has2 = (op != ListCodec::Op::PlayFile) || r.hasB;
  return true;
}

bool parseFlag01(const char* s, uint8_t& v) {
  long x = 0;
  if (!parseUInt(s, x) || x > 1) return false;
  v = (uint8_t)x;
  return true;
}

HelloVerdict helloVerdict(const char* arg, int ourVer, long& ver) {
  if (!parseUInt(arg, ver)) return HelloVerdict::BadArg;
  return ver == ourVer ? HelloVerdict::Full : HelloVerdict::ReadyOnly;
}

bool applyLvl(const Msg& m) {
  if (m.tooMany || m.argc != 2) return false;
  int slot = -1;
  for (int i = 0; i < (int)level::kSlots; i++)
    if (!strcmp(m.args[0], kSlotNames[i])) slot = i;  // регістр значущий, як і в SRC
  long db = 0;
  if (slot < 0 || !parseSInt(m.args[1], db) || db < kLevelMinDb || db > kLevelMaxDb) return false;
  level::setDb((level::Slot)slot, (int8_t)db);
  return true;
}

}  // namespace proto

