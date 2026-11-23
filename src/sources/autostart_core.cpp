#include "sources/autostart_core.h"

namespace Autostart {

Verdict decide(const Env& e) {
  if (!e.enabled) return Verdict::Disabled;
  if (e.protect) return Verdict::Protect;
  if (e.lastSrc < (uint8_t)SrcId::BT || e.lastSrc > (uint8_t)SrcId::USB) return Verdict::NoSource;
  if (e.lastSrc == (uint8_t)SrcId::SD && !e.sd) return Verdict::NoMedia;
  if (e.lastSrc == (uint8_t)SrcId::USB && !e.usbMayOpen) return Verdict::NoMedia;
  return Verdict::Start;
}

const char* verdictName(Verdict v) {
  switch (v) {
    case Verdict::Start: return "старт";
    case Verdict::Disabled: return "вимкнено (AUTOSTART=0)";
    case Verdict::Protect: return "режим захисту (crash-loop)";
    case Verdict::NoSource: return "останнього джерела немає";
    case Verdict::NoMedia: return "носія немає";
  }
  return "?";
}

Progress progress(SrcId src, PlayState st) {
  if (src == SrcId::BT) return Progress::Done;
  if (src != SrcId::SD && src != SrcId::USB) return Progress::Done;
  if (st == PlayState::Scan) return Progress::Wait;
  if (st == PlayState::Idle) return Progress::Revert;
  return Progress::Done;
}

}  // namespace Autostart
