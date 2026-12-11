#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

struct XML_ParserStruct;

namespace forkclaude {

// Plain text of one spine item for Ask Claude. Codepoints are counted exactly
// like ChapterHtmlSlimParser counts Page::visibleTextOffset (spec AC-20), so a
// page offset cuts the text at the same place the reader's page ends.
class TextExtractor {
 public:
  static constexpr uint32_t NO_CUT = UINT32_MAX;
  // Receives the plain text in pieces. Returning false stops with an error.
  using Sink = bool (*)(void* context, const char* data, size_t length);

  TextExtractor(Sink sink, void* context, uint32_t cut = NO_CUT);
  ~TextExtractor();
  TextExtractor(const TextExtractor&) = delete;
  TextExtractor& operator=(const TextExtractor&) = delete;

  // Records up to `length` counted source codepoints starting at `offset`, so
  // the caller can check the count against a word the reader laid out there.
  void setProbe(uint32_t offset, uint16_t length);

  bool begin();
  // Feeds XHTML bytes; `last` marks the end of the item. Returns false only
  // when the sink fails. A malformed item stops early and sets parseFailed().
  bool feed(const char* data, size_t length, bool last);

  uint32_t visibleCount() const { return count; }
  bool cutReached() const { return cut != NO_CUT && count >= cut; }
  bool parseFailed() const { return failed; }
  size_t bytesWritten() const { return written; }
  const std::string& probeText() const { return probe; }

 private:
  static void startElement(void* user, const char* name, const char** atts);
  static void endElement(void* user, const char* name);
  static void characterData(void* user, const char* text, int length);
  static void defaultHandlerExpand(void* user, const char* text, int length);

  void onText(const char* text, int length);
  void emitCodepoint(const unsigned char* bytes, size_t length, uint32_t codepoint);
  bool put(const char* data, size_t length);
  bool flush();
  void stop();

  Sink sink;
  void* context;
  uint32_t cut;
  XML_ParserStruct* parser = nullptr;

  // Mirrors of ChapterHtmlSlimParser's counting state.
  bool insideBody = false;
  int nonVisibleDepth = 0;
  uint32_t count = 0;

  // Output state. Counted text inside suppressed elements is not written.
  int depth = 0;
  int suppressUntilDepth = INT32_MAX;
  bool pendingSpace = false;
  bool pendingBreak = false;
  bool wroteText = false;
  bool stopped = false;
  bool failed = false;
  bool sinkFailed = false;
  bool htmlEnded = false;
  size_t written = 0;

  uint32_t probeOffset = NO_CUT;
  uint16_t probeLength = 0;
  std::string probe;

  static constexpr size_t OUT_CAP = 1024;
  char out[OUT_CAP];
  size_t outLength = 0;
};

// True when `source` (raw text at a word's offset) starts with the word as the
// reader laid it out, ignoring case, punctuation, and soft hyphens.
bool probeMatchesWord(const std::string& source, const char* word);

// Skips the words the reader adds that are not in the book's text: list
// markers and image alt text. Their source ranges point at the next real
// text, which may be on the next page. Feed one page's words in order.
class SourceWordFilter {
 public:
  bool accept(uint32_t start, const char* text);

 private:
  uint32_t altStart = UINT32_MAX;
};

}  // namespace forkclaude

#endif
