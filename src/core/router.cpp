#include "core/router.h"

#include <string.h>

#include "config.h"
#include "console/debug_cmds.h"
#include "core/events.h"
#include "proto/cmd_args.h"
#include "proto/frame.h"
#include "proto/proto_table.h"
#include "util/log.h"

namespace {

constexpr const char* TAG = "router";
QueueHandle_t s_q = nullptr;

// Лише десяткові цифри (контракт, розд. 2); логіка в proto::parseUInt (тестується в native).
bool parseInt(const char* s, long& v) { return proto::parseUInt(s, v); }

bool parseSrc(const char* s, SrcId& out) {
  if (!strcmp(s, "bt")) out = SrcId::BT;
  else if (!strcmp(s, "sd")) out = SrcId::SD;
  else if (!strcmp(s, "usb")) out = SrcId::USB;
  else if (!strcmp(s, "off")) out = SrcId::Off;
  else return false;
  return true;
}

}  // namespace

void Router::init(QueueHandle_t q) { s_q = q; }

bool Router::post(const Cmd& c) {
  if (!s_q || xQueueSend(s_q, &c, 0) != pdTRUE) {
    LOGW(TAG, "черга команд переповнена, команду відкинуто");
    return false;
  }
  return true;
}

void Router::dispatch(char* body, Origin o) {
  using proto::CmdId;
  proto::Msg m;
  if (!proto::splitBody(body, m)) return;
  LOGD(TAG, "%s: %s (арг=%u)", o == Origin::Link ? "S3" : "UART0", m.name, (unsigned)m.argc);

  if (!strcmp(m.name, "DBG")) {  // лише з UART0
#if DBG_CMDS
    if (o == Origin::Console) DebugCmds::handle(m);
    else Events::err(proto::errc::kUnknownCmd, m.name);
#else
    // M8 реліз: DBG-команд немає. З UART0 — повна тиша («не відповідає»); з UART1 (S3) — як і раніше ERR,unknown_cmd (контракт не змінено).
    if (o != Origin::Console) Events::err(proto::errc::kUnknownCmd, m.name);
#endif
    return;
  }

  const proto::CmdDef* d = nullptr;
  for (size_t i = 0; i < proto::kCmdCount; i++) {
    if (!strcmp(proto::kCmds[i].name, m.name)) { d = &proto::kCmds[i]; break; }
  }
  if (!d) { Events::err(proto::errc::kUnknownCmd, m.name); return; }
  if (m.tooMany || m.argc < d->minArgs || m.argc > d->maxArgs) {
    Events::err(proto::errc::kBadArg, d->name);
    return;
  }

  Cmd c{d->id, 0, o};
  long v = 0;
  switch (d->id) {
    case CmdId::Hb:
      return;  // лише ознака живості (час останнього валідного кадру оновлює link)
    case CmdId::Hello: {
      const proto::HelloVerdict hv = proto::helloVerdict(m.args[0], kProtoVer, v);
      if (hv == proto::HelloVerdict::BadArg) {  // нечислова / порожня версія
        Events::err(proto::errc::kBadArg, d->name);
        return;
      }
      if (hv == proto::HelloVerdict::ReadyOnly) {  // M5c4b/Q2: чужа версія — лише READY (S3 бачить proto у READY); без стану й ERR
        LOGW(TAG, "HELLO,%ld: proto_ver не збігається (наша %d), лише READY", v, kProtoVer);
        Events::ready();
        return;
      }
      c.arg = (int16_t)v;
      break;
    }
    case CmdId::Src: {
      SrcId s;
      if (!parseSrc(m.args[0], s)) { Events::err(proto::errc::kBadArg, d->name); return; }
      c.arg = (int16_t)s;
      break;
    }
    case CmdId::Shuf:
      if (!parseInt(m.args[0], v) || (v != 0 && v != 1)) { Events::err(proto::errc::kBadArg, d->name); return; }
      c.arg = (int16_t)v;
      break;
    case CmdId::Rep:
      if (!parseInt(m.args[0], v) || v < 0 || v > 2) { Events::err(proto::errc::kBadArg, d->name); return; }
      c.arg = (int16_t)v;
      break;
    case CmdId::Scope:      // M7b: будь-який state і src=off; результат — подією SCOPE
    case CmdId::Autostart: {  // M7b: те саме для AUTOSTART
      uint8_t f = 0;
      if (!proto::parseFlag01(m.args[0], f)) { Events::err(proto::errc::kBadArg, d->name); return; }
      c.arg = f;
      break;
    }
    case CmdId::List:      // M11c1: розбір двох аргументів наявною строгою parseUInt (через proto::parseListCmd), без виконання;
    case CmdId::FList:     // поганий аргумент → ERR,bad_arg,<імʼя>. Далі Cmd іде в чергу, SourceManager до c2 відповідає not_implemented.
    case CmdId::PlayFile: {
      uint16_t a = 0, b = 0;
      bool has2 = false;
      if (!proto::parseListCmd(d->id, m, a, b, has2)) { Events::err(proto::errc::kBadArg, d->name); return; }
      c.setArgs(a, b, has2);
      break;
    }
    case CmdId::Lvl:  // M6b: будь-який state і src=off; значення лише в RAM, підтверджень і подій немає
      // Без черги до app: level::setDb() — атомарний байт слота, безпечно з link_rx/console (як DBG,lvl).
      if (!proto::applyLvl(m)) Events::err(proto::errc::kBadArg, d->name);
      return;
    default:
      break;
  }
  post(c);
}

