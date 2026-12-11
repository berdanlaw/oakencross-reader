#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

struct Usage {
  uint32_t input = 0;
  uint32_t cacheWrite = 0;
  uint32_t cacheWrite1h = 0;  // part of cacheWrite billed at the 1-hour rate, when reported
  bool cacheSplitKnown = false;
  uint32_t cacheRead = 0;
  uint32_t output = 0;
};

// One content block of the assistant's reply, kept for the next turn (AC-29).
struct ResponseBlock {
  std::string type;
  std::string text;       // "text" text or "thinking" text
  std::string signature;  // "thinking"
  std::string start;      // content_block JSON from content_block_start
};

// Parses a Messages API server-sent event stream (spec AC-30). Bytes may
// arrive split anywhere.
class StreamParser {
 public:
  // Called with each piece of visible text as it arrives.
  using TextCallback = void (*)(void* context, const char* text, size_t length);

  explicit StreamParser(TextCallback onText = nullptr, void* context = nullptr) : onText(onText), context(context) {}

  void feed(const char* data, size_t length);
  // Handles a last line that had no newline.
  void finish();

  bool started() const { return messageStarted; }
  bool stopped() const { return messageStopped; }
  // Model that wrote the answer: after a server-side fallback, the last
  // fallback block's target rather than message_start's model.
  const std::string& model() const { return servedModel; }
  const std::string& stopReason() const { return reason; }
  const std::string& errorType() const { return errType; }
  const std::string& errorMessage() const { return errMessage; }
  const Usage& usage() const { return totals; }
  const std::vector<ResponseBlock>& blocks() const { return content; }
  bool fellBack() const;
  uint16_t badLines() const { return bad; }

  // The visible answer: every text block, in order.
  std::string answerText() const;
  // Content blocks to send back as the assistant turn, applying the fallback
  // echo rules. Empty text blocks are left out; the API rejects them.
  std::string historyJson() const;

 private:
  void handleLine();
  void handleEvent(const char* json);

  TextCallback onText;
  void* context;
  std::string line;
  bool lineTooLong = false;
  bool messageStarted = false;
  bool messageStopped = false;
  std::string servedModel;
  std::string reason;
  std::string errType;
  std::string errMessage;
  Usage totals;
  std::vector<ResponseBlock> content;
  uint16_t bad = 0;
};

}  // namespace forkclaude

#endif
