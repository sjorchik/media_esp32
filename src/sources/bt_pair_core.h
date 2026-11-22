#pragma once
#include <stdint.h>

// M7a. Чиста логіка BT-пари без залежності від BT-стеку, Arduino і FreeRTOS (збирається в native):
//  - вікно пари (видимість для нового телефона): таймер, повторне відкриття лише перезапускає його;
//  - лічильник автозабування: поспіль status:9 («authentication failed») під час реконекту, який ініціював модуль.
// Моменти часу — мілісекунди (millis()); порівняння безпечні при обгортанні uint32_t.
// Подій тут немає: методи повертають, що сталося, а BtSource сам шле BT,pairing, / BT,disconnected, / забуває пристрій.
class BtPairCore {
 public:
  struct Cfg {
    uint32_t windowMs;    // тривалість вікна пари (kPairWindowMs)
    uint8_t authFailMax;  // скільки status:9 поспіль → забути (kBtAuthFailForget)
    uint32_t attemptMs;   // скільки спроба реконекту вважається відкритою, поки не завершилась (kBtConnectTimeoutMs)
    uint32_t graceMs;     // скільки після завершення спроби ще приписувати їй подію GAP (kBtAuthFailGraceMs)
  };
  enum class Open : uint8_t { Opened, Restarted };

  explicit BtPairCore(const Cfg& c) : cfg_(c) {}

  // Старт BT (SRC,bt): вікно закрите, лічильник і спроба скинуті.
  void reset();

  // ---- вікно пари ----
  Open openWindow(uint32_t now);   // Opened — було закрите (шлемо BT,pairing,); Restarted — лише таймер заново (без події)
  bool windowOpen() const { return open_; }
  bool tick(uint32_t now);         // true — вікно щойно закрилось за таймером без підключення (шлемо BT,disconnected,)
  bool closeOnExit();              // вихід із src=bt: true — вікно було відкрите (шлемо BT,disconnected,)
  void onConnected();              // підключення: вікно закрито без події, лічильник 0, спроба закрита

  // ---- автозабування ----
  void attemptStarted(uint32_t now);  // модуль надіслав connect_to до збереженого пристрою
  void attemptEnded(uint32_t now);    // спроба завершилась без підключення (розрив/таймаут): лишається graceMs
  // Подія auth_cmpl із stat == kBtAuthFailStatus. peerMatch — адреса збігається зі збереженим пристроєм.
  // Рахується лише в межах спроби модуля; true — поріг досягнуто (лічильник уже скинуто, пристрій треба забути).
  bool onAuthFail(uint32_t now, bool peerMatch);
  void onForgotten();                 // пристрій забуто: лічильник 0, спроба закрита (вікно пари не чіпаємо)
  uint8_t authFails() const { return fails_; }
  bool attemptActive(uint32_t now) const { return attempt_ && !due(now, attemptUntil_); }

 private:
  static bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

  Cfg cfg_;
  bool open_ = false;
  bool attempt_ = false;
  uint8_t fails_ = 0;
  uint32_t until_ = 0;         // кінець вікна пари
  uint32_t attemptUntil_ = 0;  // до якого моменту події GAP приписуються поточній спробі
};
