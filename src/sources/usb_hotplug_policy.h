#pragma once
#include <stdint.h>

#include "core/types.h"

// M11f. Політика автовідкриття USB при появі флешки (hot-plug) — чиста логіка без Arduino, FreeRTOS і heap, тестується native.
// SourceManager::presenceTick() збирає Env з реального стану після зміни presence і викликає decide(); якщо Verdict::Open —
// той самий шлях, що й повторне SRC,usb в idle (ISource::retryMedia → STATE,usb,scan). Нових команд, подій і таймерів немає.
//
// Відкриваємо лише коли ВСІ умови: src=usb; presence 0→1 (рівно фронт, не рівень); відкриття/скан не йдуть; стан idle;
// чинного списку немає (LISTID = 0). Інакше дії немає. Одна спроба на подію вставлення гарантується умовою «фронт»:
// невдале відкриття presence не змінює, нової події 0→1 немає — повтору немає (наступна спроба лише після виймання й нової вставки).
// Для src = sd | bt | off автовідкриття немає (рішення «без автовідкриття USB» діє): лише подія MEDIA.
namespace UsbHotplug {

struct Env {
  SrcId src;         // активне джерело
  PlayState state;   // стан активного джерела (SourceManager::state())
  bool listOpen;     // є чинний список (ListHub::id() != 0)
  bool presBefore;   // MEDIA usb до зміни (DeviceState::usb() до setUsb)
  bool presAfter;    // MEDIA usb після зміни (результат UsbPresence::takeChange, уже після debounce)
  bool busy;         // відкриття або скан USB триває (state==scan або wantsFastLoop())
};

// Порядок причин відмови сталий (для логу й тестів): WrongSrc → NoInsert → Busy → Active → HasList; усе пройдено → Open.
enum class Verdict : uint8_t { Open, WrongSrc, NoInsert, Busy, Active, HasList };

inline Verdict decide(const Env& e) {
  if (e.src != SrcId::USB) return Verdict::WrongSrc;                 // sd/bt/off: лише MEDIA
  if (e.presBefore || !e.presAfter) return Verdict::NoInsert;        // потрібен саме фронт 0→1
  if (e.busy || e.state == PlayState::Scan) return Verdict::Busy;    // уже відкривається/скануємо
  if (e.state != PlayState::Idle) return Verdict::Active;            // play|pause|stop: сесія чинна, не чіпаємо
  if (e.listOpen) return Verdict::HasList;                           // idle, але список чинний: не перевідкриваємо
  return Verdict::Open;
}

inline const char* verdictName(Verdict v) {
  switch (v) {
    case Verdict::Open: return "відкрити";
    case Verdict::WrongSrc: return "не usb";
    case Verdict::NoInsert: return "не вставлення";
    case Verdict::Busy: return "відкриття/скан триває";
    case Verdict::Active: return "стан не idle";
    case Verdict::HasList: return "список чинний";
  }
  return "?";
}

}  // namespace UsbHotplug
