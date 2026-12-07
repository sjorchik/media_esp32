#pragma once
#include <stddef.h>
#include <stdint.h>

#include "proto/frame.h"       // proto::xorSum
#include "proto/list_codec.h"
#include "proto/proto_table.h"  // M11c2b: errc::* для errOf

// M11c2a. Побудова кадрів списку «на місці» (один буфер) і перевірка діапазонів. Без Arduino, FreeRTOS і heap.
// Буфер сторінки: buf[0] = '$', BODY з buf[1], далі «*XX\n». list_codec.h вимагає від буфера BODY ємності kBufCap (274),
// тому buf = kBuf = 275 Б (на стеку задачі app). Окремого буфера під wrapBody немає: сума й службові байти дописуються поруч.
namespace ListPage {

inline constexpr size_t kBuf = ListCodec::kBufCap + 1;  // 275
inline constexpr size_t kIdBuf = 48;                    // LISTID: BODY ≤ 26 Б

// BODY лежить у buf[1..len]. Дописує '$', '*XX', LF. Повертає довжину кадру (≤ 255), 0 — якщо len недійсний.
// Результат збігається з ListCodec::wrapBody (перевіряється тестом).
inline size_t seal(char* buf, size_t len) {
  static const char kHex[] = "0123456789ABCDEF";
  if (!buf || len == 0 || len > ListCodec::kBodyMax) return 0;
  buf[0] = '$';
  const uint8_t x = proto::xorSum(buf + 1, len);
  size_t p = 1 + len;
  buf[p++] = '*';
  buf[p++] = kHex[x >> 4];
  buf[p++] = kHex[x & 15];
  buf[p++] = '\n';
  buf[p] = 0;
  return p;
}

// LIST-сторінка: повний кадр у buf (cap = kBuf). n = скільки імен влізло. Повертає довжину кадру, 0 = аргументи недійсні.
template <class Names>
inline size_t trackPage(char* buf, uint16_t id, uint16_t first, uint16_t count, uint16_t total, const Names& names, uint16_t& n) {
  const ListCodec::Built b = ListCodec::buildList(buf + 1, kBuf - 1, id, first, count, total, names);
  n = b.n;
  return b.n ? seal(buf, b.len) : 0;
}

// FLIST-сторінка (те саме для папок).
template <class Folders>
inline size_t folderPage(char* buf, uint16_t id, uint16_t first, uint16_t count, uint16_t folders, const Folders& src, uint16_t& n) {
  const ListCodec::Built b = ListCodec::buildFolderList(buf + 1, kBuf - 1, id, first, count, folders, src);
  n = b.n;
  return b.n ? seal(buf, b.len) : 0;
}

// LISTID: повний кадр у buf (cap ≥ kIdBuf). Повертає довжину кадру.
inline size_t listIdFrame(char* buf, uint16_t id, uint16_t tracks, uint16_t folders, bool truncated) {
  const size_t len = ListCodec::buildListId(buf + 1, kIdBuf - 1, id, tracks, folders, truncated);
  return len ? seal(buf, len) : 0;
}

// Перевірка після розбору аргументів (роутер уже віддав bad_arg за синтаксисом): стан -> носій/список -> діапазон.
// Те саме, що ListCodec::decide після parseArgs; стан — через ListCodec::gate. Синтаксис дублюється захисно (перший, як у нормативному порядку).
inline ListCodec::Verdict check(ListCodec::Op op, const ListCodec::Ctx& c, uint16_t first, uint16_t count) {
  using ListCodec::Verdict;
  if (first < 1 || count < 1 || count > ListCodec::kMaxCount) return Verdict::BadArg;
  Verdict v = ListCodec::gate(op, c.src, c.st);
  if (v != Verdict::Ok) return v;
  if (c.tracks == 0 || c.listId == 0) return Verdict::NoMedia;
  const uint16_t limit = (op == ListCodec::Op::FList) ? c.folders : c.tracks;
  if (first > limit) return Verdict::BadArg;
  return Verdict::Ok;
}

// M11c2b. PLAYFILE після розбору аргументів роутером (синтаксис і арність уже перевірено, n ≥ 1): стан -> список -> id -> діапазон n.
// Нормативний порядок розд. 4 контракту; збігається з ListCodec::decide(Op::PlayFile) (перевіряється тестом). hasId = id задано (id = 0 теж «задано»).
inline ListCodec::Verdict checkPlayFile(const ListCodec::Ctx& c, uint16_t n, bool hasId, uint16_t id) {
  using ListCodec::Verdict;
  if (n < 1) return Verdict::BadArg;
  Verdict v = ListCodec::gate(ListCodec::Op::PlayFile, c.src, c.st);
  if (v != Verdict::Ok) return v;
  if (c.tracks == 0 || c.listId == 0) return Verdict::NoMedia;
  if (hasId && id != c.listId) return Verdict::StaleList;  // нічого не змінюється, навіть якщо n поза списком
  if (n > c.tracks) return Verdict::BadArg;
  return Verdict::Ok;
}

// Verdict -> код ERR (nullptr для Ok).
inline const char* errOf(ListCodec::Verdict v) {
  using ListCodec::Verdict;
  switch (v) {
    case Verdict::Ok: return nullptr;
    case Verdict::BadState: return proto::errc::kBadState;
    case Verdict::NoMedia: return proto::errc::kNoMedia;
    case Verdict::StaleList: return proto::errc::kStaleList;
    default: return proto::errc::kBadArg;
  }
}

}  // namespace ListPage

