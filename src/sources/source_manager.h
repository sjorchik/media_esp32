#pragma once
#include "audio/audio_out.h"
#include "config.h"
#include "core/commands.h"
#include "core/types.h"
#include "sources/isource.h"
#include "sources/list_hub.h"  // M11c2a: LISTID-лічильник і обробка LIST/FLIST (чиста логіка)

// Гарантує: активне лише одне джерело; deactivate() попереднього завершується до activate()
// нового; перемикання ідемпотентне. Викликається лише з задачі app.
class SourceManager {
 public:
  void begin(AudioOut* audio, ISource* bt, ISource* sd, ISource* usb);
  void handle(const Cmd& c);
  void loop(uint32_t nowMs);
  Res select(SrcId id);
  void resumeLast();                 // M7b: автостарт (AUTOSTART=1 у NVS): відновити останнє джерело; відмова тиха
  void onMediaChanged();
  void emitFullState();              // STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID, [TRACK, FOLDER, META, TIME] (v5; порядок — ListSeq::emitFull)
  void publishNow();                 // M4c2: надіслати STATE зараз (джерело змінило стан у loop() і хоче STATE раніше за свій ERR)

  // M11c2a: життя списку файлів. Викликає SdSource (лише задача app) у місцях, де список стає чинним / перестає бути чинним.
  // onListReady: після nav_.attach і ПЕРЕД emitTrackInfo; шле LISTID,<id>,… . onListLost: шле LISTID,0,0,0,0 один раз, лише якщо список був чинний
  // і саме цього власника (SD і USB мають окремі Playlist над спільною ареною).
  void onListReady(const Playlist& pl, bool truncated);
  void onListLost(const Playlist& pl);
#if DBG_CMDS
  struct ListDiag { uint16_t list, flist; uint32_t maxUs; };  // відповіді LIST/FLIST (uint16_t: за 65536 перейде через 0), найдовша побудова сторінки (мкс, без Link::send)
  ListDiag listDiag() const { return ldiag_; }
  void resetListDiag() { ldiag_ = ListDiag{0, 0, 0}; }
  uint16_t listId() const { return hub_.id(); }
#endif

  SrcId current() const { return cur_; }
  PlayState state() const;
  bool shuffle() const { return shuf_; }
  uint8_t repeat() const { return rep_; }
  bool scope() const { return scope_; }          // M7b
  bool autostart() const { return autostart_; }  // M7b
#if ENABLE_USB_CH376
  // M4c1: app під час скану USB чекає чергу команд kScanFastWaitTicks замість ≈10 мс (main.cpp: див. report_M4c1.md, «що лишилось»).
  bool wantsFastLoop() const { return src_[(int)cur_] && src_[(int)cur_]->wantsFastLoop(); }
#endif

 private:
  void publish(bool force);          // STATE при зміні + політика мʼюту DAC
  void emitErr(Res r, const char* detail);
  void handleList(const Cmd& c);     // M11c2a: LIST/FLIST: рівно один кадр у lo-чергу або ERR; лише з RAM-арени
  void handlePlayFile(const Cmd& c); // M11c2b: PLAYFILE: перевірки (ListPage::checkPlayFile) → ISource::playFile
  void emitListId();                 // LISTID за чинним списком (повний стан)
#if ENABLE_USB_CH376
  void presenceTick(uint32_t nowMs);  // M4c2: фонова присутність USB-флешки і MEDIA usb при зміні
#endif
  void saveLast(SrcId id);
  void persist();                    // set_v1 (формат v2): last_src + shuf + rep + scope + autostart (лише якщо змінилось)
  void autostartTick();              // M7b: завершення спроби автостарту (scan → play, або тихе повернення в off)
  void autostartEnd();               // M7b: спроба закінчена/скасована, ERR,no_media знову дозволено

  AudioOut* audio_ = nullptr;
  ISource* src_[4] = {nullptr, nullptr, nullptr, nullptr};
  SrcId cur_ = SrcId::Off;
  bool shuf_ = false;
  uint8_t rep_ = 0;
  bool scope_ = kScopeDefault != 0;          // M7b
  bool autostart_ = kAutostartDefault != 0;  // M7b
  bool asPending_ = false;                   // M7b: триває спроба автостарту sd/usb
  SrcId pubSrc_ = SrcId::Off;
  PlayState pubState_ = PlayState::Idle;
  bool pubShuf_ = false;
  uint8_t pubRep_ = 0;
  uint8_t lastSaved_ = 0;
  ListHub hub_;                              // M11c2a: власник списку, id (uint16_t, 0 зарезервовано), треків, папок: 16 Б
#if DBG_CMDS
  ListDiag ldiag_ = {0, 0, 0};               // M11c2a: лише діагностичні збірки: +8 Б
#endif
};


