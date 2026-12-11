#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

struct BookSpot {
  int spine;
  int page;
};

// Where Ask Claude may read up to after the reader followed links (spec
// AC-10, AC-11). The page shown can be ahead of where the reader is reading
// (notes at the end of a chapter or of the book), so the boundary is the
// earliest of the current page and every position saved for Back.
inline BookSpot askAnchor(const BookSpot current, const BookSpot* saved, const int savedCount) {
  BookSpot earliest = current;
  for (int i = 0; i < savedCount; i++) {
    const BookSpot& spot = saved[i];
    if (spot.spine < earliest.spine || (spot.spine == earliest.spine && spot.page < earliest.page)) earliest = spot;
  }
  return earliest;
}

}  // namespace forkclaude

#endif
