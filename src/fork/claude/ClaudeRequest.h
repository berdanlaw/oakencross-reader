#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

// Growable byte buffer for request bodies. On the device it lives in PSRAM
// (a long book is several megabytes); allocation failure is reported, never fatal.
class TextBuffer {
 public:
  TextBuffer() = default;
  ~TextBuffer();
  TextBuffer(const TextBuffer&) = delete;
  TextBuffer& operator=(const TextBuffer&) = delete;

  bool reserve(size_t capacity);
  bool append(const char* data, size_t length);
  bool append(const char* text);
  // Appends `data` as the inside of a JSON string. Invalid UTF-8 becomes U+FFFD.
  bool appendJsonEscaped(const char* data, size_t length);
  void truncate(size_t length) {
    if (length < used) used = length;
  }
  void release();

  const char* data() const { return buffer; }
  size_t size() const { return used; }
  size_t capacity() const { return allocated; }

 private:
  bool grow(size_t needed);

  char* buffer = nullptr;
  size_t used = 0;
  size_t allocated = 0;
};

struct RequestOptions {
  const char* model = "";
  const char* effort = "medium";
  bool fallbacks = true;  // server-side fallback on refusal; not offered for Haiku
  bool cacheOneHour = true;
  uint32_t maxTokens = 16000;
};

// Writes one Messages API request with streaming on (spec AC-27, AC-28):
// head and system prompt, then the first user message's text blocks, then
// earlier turns. finishForSend() closes the JSON; unfinish() reopens it so the
// conversation can grow.
class RequestWriter {
 public:
  explicit RequestWriter(TextBuffer& out) : out(out) {}

  bool begin(const RequestOptions& options, const char* system, size_t systemLength);
  // A text block of the first user message, written in pieces.
  bool openBlock();
  bool blockText(const char* text, size_t length) { return out.appendJsonEscaped(text, length); }
  bool closeBlock(bool cacheBreakpoint);
  // Ends the first user message. Later turns go after it.
  bool endFirstMessage();

  // A later user turn with one text block.
  bool addUserTurn(const char* text, size_t length);
  // A later assistant turn; `blocksJson` is a comma-separated list of content blocks.
  bool addAssistantTurn(const std::string& blocksJson);

  bool finishForSend();
  void unfinish();

  // Length up to the end of the conversation so far, to roll back a failed turn.
  size_t mark() const { return out.size(); }
  void rollback(size_t markedSize) { out.truncate(markedSize); }

 private:
  bool cacheControl();

  TextBuffer& out;
  bool cacheOneHour = true;
  bool firstBlock = true;
  size_t openLength = 0;
};

}  // namespace forkclaude

#endif
