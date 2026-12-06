#pragma once
#include <stddef.h>
#include <stdint.h>

// Таблиця команд і подій контракту proto_ver=4 (M7a + M7b). Змінювати лише разом із контрактом.
// M11c1: у таблиці вже форми v5 (LIST/FLIST/PLAYFILE з арністю), proto_ver при цьому лишається 4 до M11c2; обробників ще немає.
namespace proto {

enum class CmdId : uint8_t {
  Hello, Get, Src, Play, Pause, Toggle, Stop, Next, Prev, FNext, FPrev,
  Shuf, Rep, Hb, List, FList, PlayFile,
  Lvl,       // M6b: виконується в роутері одразу (лише RAM), у чергу до app не потрапляє
  BtPair,    // M7a: вікно видимості (лише src=bt); іде в чергу до app
  BtForget,  // M7a: забути телефон і ключі звʼязку (будь-який стан); іде в чергу до app
  Scope,     // M7b: 0 = увесь носій, 1 = лише папка поточного треку; будь-який state; іде в чергу до app
  Autostart, // M7b: 0/1 — відновлення останнього джерела після старту; будь-який state; іде в чергу до app
  DbgMedia   // ВНУТРІШНЯ (не з контракту, немає в kCmds): імітація hot-plug з DBG
};

struct CmdDef { const char* name; int8_t minArgs; int8_t maxArgs; CmdId id; };

inline constexpr CmdDef kCmds[] = {
  {"HELLO",    1, 1, CmdId::Hello},
  {"GET",      0, 0, CmdId::Get},
  {"SRC",      1, 1, CmdId::Src},
  {"PLAY",     0, 0, CmdId::Play},
  {"PAUSE",    0, 0, CmdId::Pause},
  {"TOGGLE",   0, 0, CmdId::Toggle},
  {"STOP",     0, 0, CmdId::Stop},
  {"NEXT",     0, 0, CmdId::Next},
  {"PREV",     0, 0, CmdId::Prev},
  {"FNEXT",    0, 0, CmdId::FNext},
  {"FPREV",    0, 0, CmdId::FPrev},
  {"SHUF",     1, 1, CmdId::Shuf},
  {"REP",      1, 1, CmdId::Rep},
  {"HB",       1, 1, CmdId::Hb},
  {"LVL",      2, 2, CmdId::Lvl},       // M6b: <bt|sd|usb>,<дБ -40..0>
  {"BTPAIR",   0, 0, CmdId::BtPair},    // M7a: без аргументів; зайві → ERR,bad_arg,BTPAIR
  {"BTFORGET", 0, 0, CmdId::BtForget},  // M7a: без аргументів; зайві → ERR,bad_arg,BTFORGET
  {"SCOPE",    1, 1, CmdId::Scope},     // M7b: <0|1>; інакше ERR,bad_arg,SCOPE
  {"AUTOSTART", 1, 1, CmdId::Autostart},  // M7b: <0|1>; інакше ERR,bad_arg,AUTOSTART
  {"LIST",     2, 2, CmdId::List},      // M11c1: <перший 1..65535>,<кількість 1..32>; до c2 після розбору → ERR,not_implemented,LIST
  {"FLIST",    2, 2, CmdId::FList},     // M11c1: ті самі правила; до c2 → ERR,not_implemented,FLIST
  {"PLAYFILE", 1, 2, CmdId::PlayFile},  // M11c1: <n 1..65535>[,<id 0..65535>]; до c2 → ERR,not_implemented,PLAYFILE
};
inline constexpr size_t kCmdCount = sizeof(kCmds) / sizeof(kCmds[0]);

inline const char* cmdName(CmdId id) {
  for (size_t i = 0; i < kCmdCount; i++) if (kCmds[i].id == id) return kCmds[i].name;
  return "?";
}

namespace ev {  // події WROOM → S3
inline constexpr const char* kReady  = "READY";
inline constexpr const char* kState  = "STATE";
inline constexpr const char* kMedia  = "MEDIA";
inline constexpr const char* kBt     = "BT";
inline constexpr const char* kScope  = "SCOPE";      // M7b: віддзеркалення при зміні і в повному стані
inline constexpr const char* kAutostart = "AUTOSTART";  // M7b: те саме
inline constexpr const char* kMeta   = "META";
inline constexpr const char* kTrack  = "TRACK";
inline constexpr const char* kFolder = "FOLDER";
inline constexpr const char* kTime   = "TIME";
inline constexpr const char* kListId = "LISTID";  // M11c1: лише імена для v5 (подій ще не шлемо, proto_ver = 4)
inline constexpr const char* kList   = "LIST";
inline constexpr const char* kFlist  = "FLIST";
inline constexpr const char* kErr    = "ERR";
inline constexpr const char* kHb     = "HB";
}  // namespace ev

namespace errc {  // коди ERR
inline constexpr const char* kUnknownCmd    = "unknown_cmd";
inline constexpr const char* kBadArg        = "bad_arg";
inline constexpr const char* kBadState      = "bad_state";
inline constexpr const char* kNoMedia       = "no_media";
inline constexpr const char* kReadFail      = "read_fail";
inline constexpr const char* kDecodeFail    = "decode_fail";
inline constexpr const char* kTooManyFiles  = "too_many_files";
inline constexpr const char* kNotImplemented = "not_implemented";
inline constexpr const char* kBtFail        = "bt_fail";
inline constexpr const char* kStaleList     = "stale_list";  // M11c1 (v5): PLAYFILE з id ≠ чинного LISTID
}  // namespace errc

}  // namespace proto

