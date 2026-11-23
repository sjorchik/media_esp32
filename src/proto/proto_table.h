#pragma once
#include <stddef.h>
#include <stdint.h>

// Таблиця команд і подій контракту proto_ver=4 (M7a + M7b). Змінювати лише разом із контрактом.
namespace proto {

enum class CmdId : uint8_t {
  Hello, Get, Src, Play, Pause, Toggle, Stop, Next, Prev, FNext, FPrev,
  Shuf, Rep, Hb, List, PlayFile,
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
  {"LIST",     0, 8, CmdId::List},      // зарезервовано → ERR,not_implemented
  {"PLAYFILE", 0, 8, CmdId::PlayFile},  // зарезервовано → ERR,not_implemented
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
}  // namespace errc

}  // namespace proto
