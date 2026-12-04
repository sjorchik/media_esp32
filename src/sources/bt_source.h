#pragma once
#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "sources/bt_pair_core.h"
#include "sources/bt_quiet.h"
#include "sources/isource.h"

// BT-джерело: A2DP sink (SBC) + AVRCP CT. Бібліотека pschatzmann/ESP32-A2DP без власного I2S:
// PCM йде в кільце → задача audio → AudioOut. Усі методи — з задачі app; BT-колбеки лише
// кладуть події в Inbox. Стек піднімається один раз (startStack) і далі не переініціалізується.
// Політика (M2b): BT connectable і з реконектом лише при src=bt; інакше розрив + non-connectable.
// AVRCP absolute volume вимкнено (гучність телефона — програмна на його боці).
class BtSource : public ISource {
 public:
  SrcId id() const override { return SrcId::BT; }
  bool begin() override;          // кільце, NVS (збережений пристрій); стек ще не стартує
  // M4c3: лише читання. true — BT-лінк підіймається (запит реконекту надіслано) або піднятий (розрив ще не завершено): ≈10–14 КБ heap зайняті/займатимуться.
  bool linkBusy() const { return conn_ || connecting_; }
  // M9b/B: лінк «тихий»: не busy і від останньої події (підключено/розірвано/спроба зʼєднання) минуло ≥ quietMs. До першої події — тихий.
  bool linkQuiet(uint32_t now, uint32_t quietMs) const { return BtQuiet::quiet(linkBusy(), evtSeen_, lastEvtMs_, now, quietMs); }
  void startStack();              // після Link::begin(): піднімає BT і лишає ініціалізованим
  Res activate() override;
  void deactivate() override;
  Res play() override;
  Res pause() override;
  Res stop() override;
  Res next() override;
  Res prev() override;
  Res fnext() override { return Res::BadState; }
  Res fprev() override { return Res::BadState; }
  void setRepeat(uint8_t) override {}
  void setShuffle(bool) override {}   // SHUF для bt зберігається менеджером, на відтворення не впливає
  SourceStatus status() const override;
  void loop(uint32_t nowMs) override;
  void idleLoop(uint32_t nowMs) override { service(nowMs); }
  void emitInfo() override;

  // ---- налагодження (DBG,bt…) — потокобезпечні прапорці/знімок ----
  void dump() const;
  void requestPair() { pairReq_ = true; }
  void requestForget() { forgetReq_ = true; }

  // ---- команди контракту v4 (M7a): лише з задачі app ----
  // BTPAIR: той самий код, що й DBG,bt,pair. BadState — стек не запущений, src≠bt або вже підключено до телефона.
  Res pair();
  // BTFORGET: той самий код, що й DBG,bt,forget; діє в будь-якому стані. Результат — подія BT,disconnected,.
  void forget();
  void resetStats() { resetReq_ = true; }

 private:
  void service(uint32_t now);
  PlayState derive() const;
  uint32_t posMsAt(uint32_t now) const;
  void sendTime(uint32_t now);
  void onConnected(uint32_t now);
  void onDisconnected(uint32_t now, uint32_t evAt);
  void resolveDisc(uint32_t now);        // хто розірвав: телефон / втрата звʼязку / модуль
  void sendDisconnect(uint32_t now);     // розрив A2DP поточного пристрою
  void applyScanMode(uint32_t now, bool force);
  void reportConn(bool connected);
  void savePeer();
  void saveName();
  void doForget(uint32_t now);
  Res tryPair(uint32_t now);             // перевірки + openPairWindow (спільне для BTPAIR і DBG,bt,pair)
  void openPairWindow(uint32_t now);     // відкрити/перезапустити вікно; BT,pairing, лише при відкритті
  int eraseBonds();                      // стерти ключі звʼязку в стеку (повертає кількість)
  void eraseKeysIfPending();             // M7a: відкладене стирання ключів (прапорець NVS bt_forget) перед connectable
  void clearMeta();

  bool started_ = false, active_ = false, conn_ = false, connecting_ = false;
  bool evtSeen_ = false;
  uint32_t lastEvtMs_ = 0;  // M9b/B: час останньої події зʼєднання (onConnected/onDisconnected/спроба)
  void markEvt(uint32_t now) { evtSeen_ = true; lastEvtMs_ = now; }
  bool havePeer_ = false, giveUp_ = false, suppress_ = false;
  bool nameReported_ = false, nameWatch_ = false;
  bool metaPending_ = false, metaChanged_ = false, metaForce_ = false, timeOnce_ = false;
  bool scanDisc_ = false, scanApplied_ = false;
  bool keysPending_ = false;               // M7a: ключі звʼязку ще не стерто (BTFORGET при src≠bt); дзеркало NVS bt_forget
  bool clearNameOnDisc_ = false;           // M7a: після забування при живому зʼєднанні очистити імʼя, коли прийде розрив
  bool manualDisc_ = false;                // нормальний розрив з боку телефона: без модульного реконекту
  bool discWait_ = false;                  // очікуємо disc_rsn для щойно зафіксованого розриву
  bool audioStarted_ = false;
  bool optPause_ = false;                  // оптимістична пауза: показуємо pause до підтвердження телефона
  volatile bool pairReq_ = false, forgetReq_ = false, resetReq_ = false;

  uint8_t peer_[6] = {0};
  uint8_t tries_ = 0, inactivePauses_ = 0, discRetries_ = 0;
  uint8_t lastRsn_ = 0xFF;                 // остання disc_rsn (0xFF = невідома)
  char lastWho_ = '-';                     // U=телефон, L=втрата звʼязку, M=модуль, -=ще не було
  uint8_t avrc_ = 0xFE;                    // 0xFE = невідомо
  PlayState st_ = PlayState::Idle;
  uint16_t rate_ = 0;

  uint32_t nextTryAt_ = 0, connectAt_ = 0, nameDeadline_ = 0, nameWatchEnd_ = 0;
  uint32_t scanReassertAt_ = 0, discEvtAt_ = 0, discDeadline_ = 0, discRetryAt_ = 0, heapAt_ = 0;
  uint32_t lastInactivePauseAt_ = 0, metaAt_ = 0, lastTimeAt_ = 0, optUntil_ = 0;
  uint32_t posBase_ = 0, posAt_ = 0, durS_ = 0, pendDurMs_ = 0;
  uint32_t statAt_ = 0, lastIn_ = 0, lastOut_ = 0, inRate_ = 0, outRate_ = 0;

  const char* heapTag_ = "";

  // M7a: вікно пари + лічильник автозабування (чиста логіка, тестується в native)
  BtPairCore core_{BtPairCore::Cfg{kPairWindowMs, kBtAuthFailForget, kBtConnectTimeoutMs, kBtAuthFailGraceMs}};

  char name_[33] = {0}, savedName_[33] = {0};
  char title_[kBtMetaMax + 1] = {0}, artist_[kBtMetaMax + 1] = {0}, album_[kBtMetaMax + 1] = {0};
  char pT_[kBtMetaMax + 1] = {0}, pA_[kBtMetaMax + 1] = {0}, pAl_[kBtMetaMax + 1] = {0};
};


