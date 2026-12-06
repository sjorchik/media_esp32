#pragma once
#include <stddef.h>
#include <stdint.h>

#include "core/types.h"
#include "media/playlist.h"
#include "media/playlist_lists.h"
#include "proto/list_codec.h"
#include "proto/list_page.h"
#include "proto/proto_table.h"

// M11c2a. Чиста логіка LIST/FLIST/LISTID без Arduino (тестується на ПК). Єдиний екземпляр живе в SourceManager (рішення 4).
// Знає лише Playlist (RAM-арену): носій (IMedia) сюди не підключено, heap не використовується.
//
// ВЛАСНИК СПИСКУ: ListHub запамʼятовує, чий це Playlist (вказівник). SD і USB — два обʼєкти SdSource зі своїм Playlist над
// СПІЛЬНОЮ статичною ареною; подія «список втрачено» від НЕактивного обʼєкта (наприклад, вийняли SD при src=usb) не повинна
// скидати чинний список іншого. Тому onLost(who) діє лише якщо who — власник. Вказівник читається лише при id ≠ 0.
class ListHub {
 public:
  struct Result {
    const char* err;  // != nullptr → ERR,<err>,<команда>
    size_t frameLen;  // інакше: довжина кадру в buf, який треба поставити в lo-чергу
    uint16_t n;       // скільки елементів у сторінці
  };

  uint16_t id() const { return ctr_.current(); }
  bool truncated() const { return ctr_.truncated(); }
  uint16_t tracks() const { return tracks_; }  // копія на момент onReady: Playlist не розіменовується, поки не потрібні імена
  uint16_t folders() const { return folders_; }
  const Playlist* list() const { return pl_; }

  // Скан завершено (також too_many_files): список став чинним. Повертає новий id (+1; 65535 → 1).
  uint16_t onReady(const Playlist& pl, bool truncated, uint16_t foldersWithTracks) {
    pl_ = &pl;
    tracks_ = pl.tracks();
    folders_ = foldersWithTracks;
    return ctr_.onNewList(truncated);
  }

  // Список власника who перестав бути чинним. true = треба один раз надіслати LISTID,0,0,0,0 (попередній id ≠ 0).
  bool onLost(const Playlist* who) {
    if (!pl_ || who != pl_) return false;
    pl_ = nullptr;
    tracks_ = 0;
    folders_ = 0;
    return ctr_.onInvalidate();
  }

  // Обробка LIST/FLIST (op = List|FList). buf — ListPage::kBuf байтів. Рівно один кадр на запит або ERR; жодних циклів очікування,
  // жодного звернення до носія. Порядок перевірок — нормативний (розд. 4 контракту): стан -> список -> діапазон.
  Result serve(ListCodec::Op op, SrcId src, PlayState st, uint16_t first, uint16_t count, char* buf) const {
    using ListCodec::Verdict;
    Result r{nullptr, 0, 0};
    const ListCodec::Ctx c{src, st, id(), tracks(), folders_};
    switch (ListPage::check(op, c, first, count)) {
      case Verdict::Ok: break;
      case Verdict::BadState: r.err = proto::errc::kBadState; return r;
      case Verdict::NoMedia: r.err = proto::errc::kNoMedia; return r;
      case Verdict::StaleList: r.err = proto::errc::kStaleList; return r;
      default: r.err = proto::errc::kBadArg; return r;
    }
    if (!pl_) { r.err = proto::errc::kNoMedia; return r; }  // інваріант: id ≠ 0 ⇒ pl_ задано; захист
    if (op == ListCodec::Op::FList) {
      const PlaylistLists::Folders f(*pl_);
      r.frameLen = ListPage::folderPage(buf, id(), first, count, folders_, f, r.n);
    } else {
      const PlaylistLists::Names nm(*pl_);
      r.frameLen = ListPage::trackPage(buf, id(), first, count, tracks_, nm, r.n);
    }
    if (!r.frameLen) r.err = proto::errc::kBadArg;  // недосяжно після check(); без кадру ніколи нічого не шлемо
    return r;
  }

 private:
  const Playlist* pl_ = nullptr;  // власник чинного списку (nullptr = списку немає)
  ListCodec::ListIdCounter ctr_;  // 5 Б (+1 вирівнювання)
  uint16_t tracks_ = 0;           // довжина чинного списку
  uint16_t folders_ = 0;          // записів FLIST чинного списку
};

namespace ListSeq {
// Порядок повного стану (GET, відповідь на HELLO), контракт v5: STATE, MEDIA, BT, SCOPE, AUTOSTART, LISTID, далі інформація джерела
// (TRACK, FOLDER, META, TIME). Sink має методи state(), media(), bt(), scope(), autostart(), listId(), info().
template <class Sink>
inline void emitFull(Sink& s) {
  s.state();
  s.media();
  s.bt();
  s.scope();
  s.autostart();
  s.listId();
  s.info();
}
}  // namespace ListSeq
