#pragma once

#include <cstdint>
#include <string>
#include <vector>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

class GfxRenderer;

namespace forkclaude {

// Word-wraps plain text into pages for the answer and notes screens. Lines
// are byte spans of the caller's string, so no per-line copies are held.
// Call wrap() and draw() under the render lock: both measure with the renderer.
class TextPager {
 public:
  void wrap(const GfxRenderer& renderer, int fontId, const std::string& text, int maxWidth, int maxHeight);
  void draw(const GfxRenderer& renderer, int fontId, const std::string& text, int x, int y, int page) const;

  int pageCount() const;
  // Page holding the byte at `offset` of the wrapped text.
  int pageForOffset(uint32_t offset) const;
  int lineCount() const { return static_cast<int>(lines.size()); }
  void clear() { lines.clear(); }

 private:
  struct Line {
    uint32_t start;
    uint16_t length;
  };
  std::vector<Line> lines;
  int linesPerPage = 1;
  int lineHeight = 1;
};

}  // namespace forkclaude

#endif
