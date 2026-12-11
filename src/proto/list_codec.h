#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "core/types.h"   // SrcId, PlayState (лише enum-и й inline-функції)
#include "proto/frame.h"  // proto::xorSum (для wrapBody)
#include "util/utf8.h"    // Utf8::copySafe

// M11b. Чиста логіка списку файлів для UART-контракту v5 (LIST / FLIST / PLAYFILE / LISTID).
// Без Arduino, FreeRTOS і heap: усі буфери передає викликач. Не залежить від Playlist: дані через accessor-и (шаблонні параметри).
// M12b: запис FLIST = 4 поля (proto_ver 6); решта — як у M11b/M11c.
//
// Контракт accessor-ів (їх реалізує адаптер у M11c над Playlist):
//   Names::trackName(uint16_t num, char* out, size_t cap) const -> bool
//       num = номер треку з 1 (як у TRACK). Пише імʼя без ".mp3" (NUL-термінована, можна обрізану до cap-1). false = такого треку немає.
//       Модуль викликає з cap = kRawNameCap (128): імена довші за 127 Б адаптер обрізає сам; перші 96 Б від цього не страждають.
//   Folders::folder(uint16_t k, uint8_t& depth, uint16_t& firstTrack, uint16_t& count, char* name, size_t cap) const -> bool
//       M12b (v6): k = номер запису FLIST з 1; записи йдуть у pre-order: корінь "/" (depth 0) завжди першим, якщо є хоч один трек;
//       проміжні папки (count = 0, але нижче є треки) видаються, порожні гілки — ні. depth = 0 (корінь) … 15;
//       firstTrack = перший трек папки (з 1; у проміжної = перший трек наступного запису), count = кількість власних треків,
//       name = остання компонента шляху ("/" для кореня).
// Повернення збирачів: Built{n, len}: n = скільки елементів влізло (0 = аргументи недійсні), len = довжина BODY (без '$', '*XX', LF).
namespace ListCodec {

inline constexpr size_t kBodyMax = 250;        // 255 - '$' - "*XX" - LF
inline constexpr size_t kFrameMax = 255;
inline constexpr size_t kTrackNameMax = 96;    // імʼя треку, байти, ДО екранування (межа UTF-8)
inline constexpr size_t kFolderNameMax = 48;   // імʼя папки, як у FOLDER
inline constexpr size_t kRawNameCap = 128;     // буфер, у який accessor віддає сире імʼя
inline constexpr uint16_t kMaxCount = 32;      // LIST/FLIST: кількість у запиті 1..32
inline constexpr size_t kBufCap = kBodyMax + 24;  // мінімальна ємність буфера BODY у збирачах (запас під зсув заголовка)
inline constexpr size_t kFrameBufCap = kFrameMax + 1;  // буфер для wrapBody (з NUL)

struct Built {
  uint16_t n;
  size_t len;
};

namespace detail {

inline size_t digits(uint32_t v) {
  size_t d = 1;
  while (v >= 10) { v /= 10; d++; }
  return d;
}

inline size_t putUInt(char* out, uint32_t v) {
  char t[10];
  size_t n = 0;
  do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
  for (size_t i = 0; i < n; i++) out[i] = t[n - 1 - i];
  return n;
}

// Довжина символу за провідним байтом (вхід уже пройшов Utf8::copySafe, тому коректний).
inline size_t charLen(uint8_t c) {
  if (c < 0x80) return 1;
  if (c >= 0xC2 && c < 0xE0) return 2;
  if (c >= 0xE0 && c < 0xF0) return 3;
  if (c >= 0xF0 && c < 0xF5) return 4;
  return 1;
}

// Екранування як у META/FOLDER (frame.cpp::escapeImpl: % , * $ і байти < 0x20 -> %XX; решта як є).
// escapeImpl лежить в анонімному просторі імен frame.cpp, тому підключити його не можна (frame.cpp змінювати заборонено).
// Правило збігається 1:1; порівняння з encodeFrame варто додати в M11c (див. report_M11b.md).
// Пише не більше limit байтів, обрізання лише по межі символу/escape-послідовності. out == nullptr — лише вимір.
// *truncated = true, якщо щось не влізло.
inline size_t escapeInto(const char* s, char* out, size_t limit, bool* truncated) {
  static const char kHex[] = "0123456789ABCDEF";
  size_t w = 0, i = 0;
  bool cut = false;
  while (s[i]) {
    uint8_t c = (uint8_t)s[i];
    bool special = c < 0x20 || c == '%' || c == ',' || c == '*' || c == '$';
    size_t take = special ? 1 : charLen(c);
    size_t need = special ? 3 : take;
    if (w + need > limit) { cut = true; break; }
    if (out) {
      if (special) {
        out[w] = '%';
        out[w + 1] = kHex[c >> 4];
        out[w + 2] = kHex[c & 15];
      } else {
        memcpy(out + w, s + i, take);
      }
    }
    w += need;
    i += take;
  }
  if (truncated) *truncated = cut;
  return w;
}

// Спільне ядро сторінки: BODY = <NAME>,<id>,<перший>,<n><елемент1><елемент2>…, де кожен елемент починається з коми.
// Писар W: size_t operator()(uint16_t num, char* dst, size_t limit, bool firstItem): пише елемент (з провідною комою) не більше limit байтів
// і повертає довжину; 0 = не влізло (дозволено лише для не першого елемента: перший завжди пишеться, якщо треба — з обрізанням імені).
template <class W>
inline Built pagedCore(char* out, size_t cap, const char* name, uint16_t id, uint16_t first, uint16_t count, uint16_t total, W& wr) {
  Built r{0, 0};
  if (!out || cap < kBufCap || first < 1 || count < 1 || count > kMaxCount || first > total) return r;
  const size_t nl = strlen(name);
  const size_t hdrMax = nl + 1 + 5 + 1 + 5 + 1 + 2;  // NAME,id,first,n з максимальними розрядами
  uint32_t left = (uint32_t)total - first + 1;
  uint16_t maxN = (uint16_t)(count < left ? count : left);
  char* items = out + hdrMax;
  size_t used = 0;
  uint16_t n = 0;
  while (n < maxN) {
    size_t hdrNext = nl + 1 + digits(id) + 1 + digits(first) + 1 + digits((uint32_t)n + 1);
    if (hdrNext + used >= kBodyMax) break;  // розряд n зріс і місця вже немає
    size_t k = wr((uint16_t)(first + n), items + used, kBodyMax - hdrNext - used, n == 0);
    if (!k) break;
    used += k;
    n++;
  }
  if (!n) return r;
  size_t hdr = nl + 1 + digits(id) + 1 + digits(first) + 1 + digits(n);
  memmove(out + hdr, items, used);
  size_t p = 0;
  memcpy(out, name, nl);
  p += nl;
  out[p++] = ',';
  p += putUInt(out + p, id);
  out[p++] = ',';
  p += putUInt(out + p, first);
  out[p++] = ',';
  p += putUInt(out + p, n);
  r.n = n;
  r.len = hdr + used;
  out[r.len] = 0;
  return r;
}

template <class Names>
struct TrackWriter {
  const Names& src;
  size_t operator()(uint16_t num, char* dst, size_t limit, bool firstItem) {
    char raw[kRawNameCap];
    raw[0] = 0;
    if (!src.trackName(num, raw, sizeof raw)) raw[0] = 0;  // імені немає — порожнє поле, список не рветься
    char nm[kTrackNameMax + 1];
    Utf8::copySafe(nm, sizeof nm, raw);
    if (limit < 1) return 0;
    dst[0] = ',';
    bool cut = false;
    size_t w = escapeInto(nm, dst + 1, limit - 1, &cut);
    if (cut && !firstItem) return 0;  // не перший елемент не обрізаємо: S3 продовжить з перший+n
    return 1 + w;
  }
};

template <class Folders>
struct FolderWriter {
  const Folders& src;
  size_t operator()(uint16_t k, char* dst, size_t limit, bool firstItem) {
    uint8_t dp = 0;
    uint16_t ft = 0, cnt = 0;
    char raw[kRawNameCap];
    raw[0] = 0;
    if (!src.folder(k, dp, ft, cnt, raw, sizeof raw)) { dp = 0; ft = 0; cnt = 0; raw[0] = 0; }
    char nm[kFolderNameMax + 1];
    Utf8::copySafe(nm, sizeof nm, raw);
    size_t pre = 1 + digits(dp) + 1 + digits(ft) + 1 + digits(cnt) + 1;  // ",<глибина>,<трек>,<кількість>,"
    if (limit < pre) return 0;
    size_t p = 0;
    dst[p++] = ',';
    p += putUInt(dst + p, dp);
    dst[p++] = ',';
    p += putUInt(dst + p, ft);
    dst[p++] = ',';
    p += putUInt(dst + p, cnt);
    dst[p++] = ',';
    bool cut = false;
    size_t w = escapeInto(nm, dst + p, limit - p, &cut);
    if (cut && !firstItem) return 0;
    return p + w;
  }
};

}  // namespace detail

// LIST,<id>,<перший>,<n>,<імʼя1>,…  Перший 1..total, count 1..32. n ≥ 1, якщо аргументи дійсні (навіть для надто довгого першого імені: його обрізано).
template <class Names>
inline Built buildList(char* out, size_t cap, uint16_t id, uint16_t first, uint16_t count, uint16_t total, const Names& names) {
  detail::TrackWriter<Names> w{names};
  return detail::pagedCore(out, cap, "LIST", id, first, count, total, w);
}

// FLIST,<id>,<перший>,<n>,<глибина1>,<трек1>,<кількість1>,<імʼя1>,…  (v6: 4 поля на запис). Перший 1..folders (записи FLIST), count 1..32.
// <n> = скільки записів влізло (BODY ≤ 250 Б); запис не розрізається; перший запис сторінки завжди влізає (імʼя ≤ 48 Б → ≤ 144 Б після екранування).
template <class Folders>
inline Built buildFolderList(char* out, size_t cap, uint16_t id, uint16_t first, uint16_t count, uint16_t folders, const Folders& src) {
  detail::FolderWriter<Folders> w{src};
  return detail::pagedCore(out, cap, "FLIST", id, first, count, folders, w);
}

// LISTID,<id>,<треків>,<папок>,<обрізано>. id == 0 -> усі поля 0. Повертає довжину (cap ≥ 32).
inline size_t buildListId(char* out, size_t cap, uint16_t id, uint16_t tracks, uint16_t folders, bool truncated) {
  if (!out || cap < 32) return 0;
  if (id == 0) { tracks = 0; folders = 0; truncated = false; }
  size_t p = 0;
  memcpy(out, "LISTID,", 7);
  p = 7;
  p += detail::putUInt(out + p, id);
  out[p++] = ',';
  p += detail::putUInt(out + p, tracks);
  out[p++] = ',';
  p += detail::putUInt(out + p, folders);
  out[p++] = ',';
  out[p++] = truncated ? '1' : '0';
  out[p] = 0;
  return p;
}

// BODY -> "$BODY*XX\n" (сума — наявна proto::xorSum). Повертає довжину кадру, 0 = не влізло (кадр ≤ 255 Б, cap ≥ len+6).
inline size_t wrapBody(const char* body, size_t len, char* out, size_t cap) {
  if (!body || !out || len == 0 || len > kBodyMax || cap < len + 6) return 0;
  static const char kHex[] = "0123456789ABCDEF";
  out[0] = '$';
  memcpy(out + 1, body, len);
  uint8_t x = proto::xorSum(body, len);
  size_t p = 1 + len;
  out[p++] = '*';
  out[p++] = kHex[x >> 4];
  out[p++] = kHex[x & 15];
  out[p++] = '\n';
  out[p] = 0;
  return p;
}

// Перевірка даних папок (для DBG/assert): v6. Запис 1 = корінь (depth 0), починається з треку 1; кожен наступний починається там, де скінчився
// попередній (діапазони суцільні й не перекриваються; у проміжної count = 0 і firstTrack = перший трек наступного запису);
// pre-order: depth запису ≤ depth попереднього + 1 (батько = найближчий попередній із depth−1, тож предки завжди присутні);
// останній запис має ≥1 власний трек (хвіст без треків недопустимий); Σкількостей = треків; порожній список (tracks = 0) → 0 папок.
template <class Folders>
inline bool foldersConsistent(const Folders& src, uint16_t folders, uint16_t tracks) {
  if (tracks == 0) return folders == 0;
  if (folders == 0) return false;
  uint32_t next = 1;
  int prevDepth = -1;
  for (uint16_t k = 1; k <= folders; k++) {
    uint8_t dp = 0;
    uint16_t ft = 0, cnt = 0;
    char nm[kRawNameCap];
    if (!src.folder(k, dp, ft, cnt, nm, sizeof nm)) return false;
    if (k == 1 && dp != 0) return false;
    if (k > 1 && dp == 0) return false;               // корінь лише один і лише першим
    if ((int)dp > prevDepth + 1) return false;
    if (ft != next) return false;
    if (cnt == 0 && k == folders) return false;
    next += cnt;
    prevDepth = dp;
  }
  return next == (uint32_t)tracks + 1;
}

// ---- Лічильник LISTID ----
// +1 лише для нового чинного списку; 65535 -> 1 (0 зарезервовано = «списку немає»); id не повторюється після скидання
// (last_ — останній виданий, cur_ — чинний). RAM: 5 Б.
class ListIdCounter {
 public:
  uint16_t current() const { return cur_; }
  bool truncated() const { return trunc_; }
  // Список став чинним (кінець скану, також при too_many_files). Повертає новий id.
  uint16_t onNewList(bool truncated) {
    last_ = (last_ == 0xFFFF) ? (uint16_t)1 : (uint16_t)(last_ + 1);
    cur_ = last_;
    trunc_ = truncated;
    return cur_;
  }
  // Список перестав бути чинним. true = треба один раз надіслати LISTID,0,0,0,0 (лише якщо попередній id ≠ 0).
  bool onInvalidate() {
    bool had = cur_ != 0;
    cur_ = 0;
    trunc_ = false;
    return had;
  }

 private:
  uint16_t last_ = 0, cur_ = 0;
  bool trunc_ = false;
};

// Порядок повного стану (GET, відповідь на HELLO) у v5. LISTID завжди, ПЕРЕД TRACK. Після META/TIME активного джерела — як у v4.
inline constexpr const char* kFullStateOrder[] = {"STATE", "MEDIA", "BT", "SCOPE", "AUTOSTART", "LISTID", "TRACK", "FOLDER", "META", "TIME"};
inline constexpr size_t kFullStateCount = sizeof(kFullStateOrder) / sizeof(kFullStateOrder[0]);

// ---- Матриця станів і перевірка аргументів ----
enum class Op : uint8_t { List, FList, PlayFile };
enum class Verdict : uint8_t { Ok, BadState, BadArg, NoMedia, StaleList };  // у M11c: BadState/BadArg/NoMedia -> Res, StaleList -> ERR,stale_list

// Лише (src, state): off|bt -> BadState; sd/usb: scan -> BadState, idle -> NoMedia, stop|play|pause -> Ok. Однакова для LIST, FLIST, PLAYFILE.
inline Verdict gate(Op, SrcId src, PlayState st) {
  if (src != SrcId::SD && src != SrcId::USB) return Verdict::BadState;
  switch (st) {
    case PlayState::Scan: return Verdict::BadState;
    case PlayState::Idle: return Verdict::NoMedia;
    default: return Verdict::Ok;  // Stop, Play, Pause
  }
}

struct Args {
  uint16_t a = 0;     // LIST/FLIST: перший; PLAYFILE: n
  uint16_t b = 0;     // LIST/FLIST: кількість; PLAYFILE: id (якщо hasB)
  bool hasB = false;  // PLAYFILE: id задано
};

// Синтаксична перевірка аргументів. argv — вже розкодовані рядки (proto::Msg.args), tooMany = Msg.tooMany.
// Parse: bool(const char*, uint32_t&) — СТРОГИЙ беззнаковий десятковий розбір (без '+', пробілів, 0x, дробових, переповнення);
// у M11c підключається наявна функція з proto/cmd_args. LIST/FLIST: рівно 2 числа, перший 1..65535, кількість 1..32.
// PLAYFILE: 1 або 2 числа, n 1..65535, id 0..65535.
template <class Parse>
inline Verdict parseArgs(Op op, const char* const* argv, size_t argc, bool tooMany, Args& out, Parse parse) {
  out = Args();
  if (tooMany) return Verdict::BadArg;
  uint32_t v1 = 0, v2 = 0;
  if (op == Op::PlayFile) {
    if (argc < 1 || argc > 2) return Verdict::BadArg;
    if (!parse(argv[0], v1) || v1 < 1 || v1 > 65535) return Verdict::BadArg;
    out.a = (uint16_t)v1;
    if (argc == 2) {
      if (!parse(argv[1], v2) || v2 > 65535) return Verdict::BadArg;
      out.b = (uint16_t)v2;
      out.hasB = true;
    }
    return Verdict::Ok;
  }
  if (argc != 2) return Verdict::BadArg;
  if (!parse(argv[0], v1) || v1 < 1 || v1 > 65535) return Verdict::BadArg;
  if (!parse(argv[1], v2) || v2 < 1 || v2 > kMaxCount) return Verdict::BadArg;
  out.a = (uint16_t)v1;
  out.b = (uint16_t)v2;
  return Verdict::Ok;
}

struct Ctx {
  SrcId src;
  PlayState st;
  uint16_t listId;   // чинний LISTID (0 = немає)
  uint16_t tracks;
  uint16_t folders;  // записів FLIST
};

// Повне рішення. Порядок перевірок: (1) аргументи (BadArg) -> (2) стан (BadState/NoMedia) -> (3) PLAYFILE: id ≠ чинного (StaleList) -> (4) діапазон (BadArg).
// Порожній список у дозволеному стані (tracks == 0) -> NoMedia.
template <class Parse>
inline Verdict decide(Op op, const char* const* argv, size_t argc, bool tooMany, const Ctx& c, Parse parse, Args& out) {
  Verdict v = parseArgs(op, argv, argc, tooMany, out, parse);
  if (v != Verdict::Ok) return v;
  v = gate(op, c.src, c.st);
  if (v != Verdict::Ok) return v;
  if (c.tracks == 0 || c.listId == 0) return Verdict::NoMedia;
  if (op == Op::PlayFile && out.hasB && out.b != c.listId) return Verdict::StaleList;
  uint16_t limit = (op == Op::FList) ? c.folders : c.tracks;
  if (out.a > limit) return Verdict::BadArg;
  return Verdict::Ok;
}

// PLAYFILE: n = поточний трек -> перезапуск з 0 без повторних TRACK/FOLDER/META; інакше звичайний старт.
enum class PlayKind : uint8_t { Start, Restart };
inline PlayKind playKind(uint16_t n, uint16_t cur) { return n == cur ? PlayKind::Restart : PlayKind::Start; }

}  // namespace ListCodec

