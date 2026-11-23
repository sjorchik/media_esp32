#include "media/scope.h"

namespace Scope {

Range range(const Playlist& pl, bool folderOnly, uint16_t cur) {
  const uint16_t total = pl.tracks();
  if (folderOnly && total) {
    const int f = pl.folderOf(cur);
    if (f >= 0 && pl.folderTracks(f) > 0) return Range{pl.folderFirst(f), pl.folderTracks(f)};
  }
  return Range{0, total};
}

bool trackPos(const Playlist& pl, bool folderOnly, uint16_t cur, uint16_t& n, uint16_t& total) {
  if (cur >= pl.tracks()) return false;
  const Range r = range(pl, folderOnly, cur);
  n = (uint16_t)(cur - r.lo + 1);
  total = r.cnt;
  return true;
}

bool folderJump(const Playlist& pl, uint16_t cur, bool next, uint16_t& to) {
  const uint16_t total = pl.tracks();
  const int f = pl.folderOf(cur);
  if (f < 0 || !total) return false;
  const uint32_t first = pl.folderFirst(f);
  if (next) {  // наступна папка починається одразу за кінцем поточної; за останньою — перша
    const uint32_t end = first + pl.folderTracks(f);
    to = end >= total ? 0 : (uint16_t)end;
    return true;
  }
  // перша доріжка папки, що містить трек перед першим треком поточної (циклічно)
  const int pf = pl.folderOf((uint16_t)(first ? first - 1 : total - 1));
  if (pf < 0) return false;
  to = pl.folderFirst(pf);
  return true;
}

}  // namespace Scope
