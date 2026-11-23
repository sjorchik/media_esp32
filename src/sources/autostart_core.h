#pragma once
#include <stdint.h>

#include "core/types.h"

// M7b: логіка автостарту (AUTOSTART=1) без заліза й FreeRTOS — тестується native.
// SourceManager збирає Env з реального стану, викликає decide() на старті й progress() у loop().
namespace Autostart {

struct Env {
  bool enabled;      // AUTOSTART з NVS (за замовчуванням kAutostartDefault)
  bool protect;      // BootGuard::protect(): crash-loop → автостарт заборонено
  uint8_t lastSrc;   // останнє джерело з NVS (SrcId: 0 off, 1 bt, 2 sd, 3 usb)
  bool sd;           // картку виявлено
  bool usbMayOpen;   // USB: флешка є або присутність ще невідома (відкриття дозволено)
};

enum class Verdict : uint8_t { Start, Disabled, Protect, NoSource, NoMedia };

// Старт дозволено лише коли: ввімкнено, не crash-loop, останнє джерело ∈ {bt,sd,usb}, носій для sd/usb є.
// Порядок причин відмови сталий (для логу й тестів): Disabled → Protect → NoSource → NoMedia.
Verdict decide(const Env& e);
const char* verdictName(Verdict v);

enum class Progress : uint8_t { Wait, Done, Revert };

// Стан спроби автостарту після select(): sd/usb у scan — чекаємо; idle (відкриття не вдалось / порожній носій) —
// повертаємось у src=off без ERR; stop/play/pause — автостарт завершено. bt завершується одразу.
Progress progress(SrcId src, PlayState st);

}  // namespace Autostart
