#include "ClaudeTextPager.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <GfxRenderer.h>

#include <algorithm>
#include <cstring>

namespace forkclaude {

namespace {

constexpr size_t MAX_TOKEN_BYTES = 96;
// Stack buffers stay under 256 bytes; a screen line is far shorter.
constexpr size_t MAX_LINE_BYTES = 240;

bool isSpace(const char c) { return c == ' ' || c == '\t' || c == '\r'; }

int measure(const GfxRenderer& renderer, const int fontId, const char* text, const size_t length) {
  char buffer[MAX_TOKEN_BYTES + 1];
  const size_t n = std::min(length, MAX_TOKEN_BYTES);
  memcpy(buffer, text, n);
  buffer[n] = '\0';
  return renderer.getTextWidth(fontId, buffer);
}

}  // namespace

void TextPager::wrap(const GfxRenderer& renderer, const int fontId, const std::string& text, const int maxWidth,
                     const int maxHeight) {
  lines.clear();
  lineHeight = std::max(1, renderer.getLineHeight(fontId));
  linesPerPage = std::max(1, maxHeight / lineHeight);
  const int spaceWidth = renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR);
  const char* data = text.data();
  const uint32_t size = static_cast<uint32_t>(text.size());

  uint32_t lineStart = 0;
  uint32_t lineEnd = 0;
  int lineWidth = 0;
  bool lineOpen = false;
  const auto flush = [&](const uint32_t next) {
    lines.push_back({lineStart, static_cast<uint16_t>(lineEnd - lineStart)});
    lineStart = lineEnd = next;
    lineWidth = 0;
    lineOpen = false;
  };

  uint32_t i = 0;
  while (i < size) {
    if (data[i] == '\n') {
      if (!lineOpen) lineStart = lineEnd = i;
      flush(i + 1);
      i++;
      continue;
    }
    if (isSpace(data[i])) {
      i++;
      continue;
    }
    const uint32_t tokenStart = i;
    while (i < size && data[i] != '\n' && !isSpace(data[i]) && i - tokenStart < MAX_TOKEN_BYTES) i++;
    // Keep UTF-8 sequences whole when the byte cap splits a long token.
    while (i < size && i - tokenStart > 1 && (static_cast<unsigned char>(data[i]) & 0xC0) == 0x80) i--;
    const uint32_t tokenEnd = i;
    const int tokenWidth = measure(renderer, fontId, data + tokenStart, tokenEnd - tokenStart);
    if (!lineOpen) {
      lineStart = tokenStart;
      lineEnd = tokenEnd;
      lineWidth = tokenWidth;
      lineOpen = true;
    } else if (lineWidth + spaceWidth + tokenWidth <= maxWidth && tokenEnd - lineStart <= MAX_LINE_BYTES) {
      lineEnd = tokenEnd;
      lineWidth += spaceWidth + tokenWidth;
    } else {
      flush(tokenStart);
      lineEnd = tokenEnd;
      lineWidth = tokenWidth;
      lineOpen = true;
    }
  }
  if (lineOpen) flush(size);
}

int TextPager::pageCount() const {
  const int count = static_cast<int>(lines.size());
  return std::max(1, (count + linesPerPage - 1) / linesPerPage);
}

int TextPager::pageForOffset(const uint32_t offset) const {
  int line = 0;
  while (line + 1 < static_cast<int>(lines.size()) && lines[line + 1].start <= offset) line++;
  return line / linesPerPage;
}

void TextPager::draw(const GfxRenderer& renderer, const int fontId, const std::string& text, const int x, const int y,
                     const int page) const {
  char buffer[MAX_LINE_BYTES + 1];
  const int first = page * linesPerPage;
  const int last = std::min(first + linesPerPage, static_cast<int>(lines.size()));
  for (int i = first; i < last; i++) {
    const Line& line = lines[i];
    if (line.length == 0 || line.start + line.length > text.size()) continue;
    const size_t n = std::min(static_cast<size_t>(line.length), MAX_LINE_BYTES);
    memcpy(buffer, text.data() + line.start, n);
    buffer[n] = '\0';
    renderer.drawText(fontId, x, y + (i - first) * lineHeight, buffer);
  }
}

}  // namespace forkclaude

#endif
