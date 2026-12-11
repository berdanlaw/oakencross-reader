#include "ClaudeStream.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <ArduinoJson.h>

#include <cstring>

namespace forkclaude {

namespace {

// Longest event line kept. Thinking signatures are the longest real lines.
constexpr size_t LINE_CAP = 256 * 1024;

void readUsage(JsonObjectConst usage, Usage& totals) {
  if (usage.isNull()) return;
  totals.input = usage["input_tokens"] | totals.input;
  totals.cacheWrite = usage["cache_creation_input_tokens"] | totals.cacheWrite;
  totals.cacheRead = usage["cache_read_input_tokens"] | totals.cacheRead;
  totals.output = usage["output_tokens"] | totals.output;
  JsonObjectConst split = usage["cache_creation"];
  if (!split.isNull()) {
    totals.cacheWrite1h = split["ephemeral_1h_input_tokens"] | totals.cacheWrite1h;
    totals.cacheSplitKnown = true;
  }
}

}  // namespace

void StreamParser::feed(const char* data, const size_t length) {
  const char* p = data;
  const char* end = data + length;
  while (p < end) {
    const char* newline = static_cast<const char*>(memchr(p, '\n', end - p));
    const char* stop = newline ? newline : end;
    if (!lineTooLong) {
      if (line.size() + (stop - p) > LINE_CAP) {
        lineTooLong = true;
        line.clear();
      } else {
        line.append(p, stop - p);
      }
    }
    if (!newline) break;
    handleLine();
    p = newline + 1;
  }
}

void StreamParser::finish() {
  if (!line.empty() || lineTooLong) handleLine();
}

void StreamParser::handleLine() {
  if (lineTooLong) {
    bad++;
  } else {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.compare(0, 5, "data:") == 0) {
      const size_t at = line.size() > 5 && line[5] == ' ' ? 6 : 5;
      handleEvent(line.c_str() + at);
    }
  }
  line.clear();
  lineTooLong = false;
}

void StreamParser::handleEvent(const char* json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) {
    bad++;
    return;
  }
  const char* type = doc["type"] | "";
  if (strcmp(type, "message_start") == 0) {
    messageStarted = true;
    servedModel = doc["message"]["model"] | "";
    readUsage(doc["message"]["usage"], totals);
  } else if (strcmp(type, "content_block_start") == 0) {
    const size_t index = doc["index"] | content.size();
    if (index > content.size() + 64) {
      bad++;
      return;
    }
    if (content.size() <= index) content.resize(index + 1);
    ResponseBlock& block = content[index];
    JsonObjectConst start = doc["content_block"];
    block.type = start["type"] | "";
    block.start.clear();
    serializeJson(start, block.start);
    if (block.type == "text") {
      block.text = start["text"] | "";
      if (onText && !block.text.empty()) onText(context, block.text.data(), block.text.size());
    } else if (block.type == "thinking") {
      block.text = start["thinking"] | "";
      block.signature = start["signature"] | "";
    } else if (block.type == "fallback") {
      const char* to = start["to"]["model"] | "";
      if (*to) servedModel = to;
    }
  } else if (strcmp(type, "content_block_delta") == 0) {
    const size_t index = doc["index"] | SIZE_MAX;
    if (index >= content.size()) {
      bad++;
      return;
    }
    ResponseBlock& block = content[index];
    JsonObjectConst delta = doc["delta"];
    const char* deltaType = delta["type"] | "";
    if (strcmp(deltaType, "text_delta") == 0) {
      const char* text = delta["text"] | "";
      const size_t length = strlen(text);
      block.text.append(text, length);
      if (onText && length && block.type == "text") onText(context, text, length);
    } else if (strcmp(deltaType, "thinking_delta") == 0) {
      block.text += delta["thinking"] | "";
    } else if (strcmp(deltaType, "signature_delta") == 0) {
      block.signature += delta["signature"] | "";
    }
  } else if (strcmp(type, "message_delta") == 0) {
    const char* stop = doc["delta"]["stop_reason"] | "";
    if (*stop) reason = stop;
    readUsage(doc["usage"], totals);
  } else if (strcmp(type, "message_stop") == 0) {
    messageStopped = true;
  } else if (strcmp(type, "error") == 0) {
    errType = doc["error"]["type"] | "error";
    errMessage = doc["error"]["message"] | "";
  }
}

bool StreamParser::fellBack() const {
  for (const auto& block : content) {
    if (block.type == "fallback") return true;
  }
  return false;
}

std::string StreamParser::answerText() const {
  std::string text;
  for (const auto& block : content) {
    if (block.type == "text") text += block.text;
  }
  return text;
}

std::string StreamParser::historyJson() const {
  // After a mid-output fallback, only text and fallback blocks before the
  // last fallback block are sent back.
  size_t lastFallback = 0;
  for (size_t i = 0; i < content.size(); i++) {
    if (content[i].type == "fallback") lastFallback = i;
  }
  std::string out;
  for (size_t i = 0; i < content.size(); i++) {
    const ResponseBlock& block = content[i];
    if (block.type.empty()) continue;
    const bool isText = block.type == "text";
    if (i < lastFallback && !isText && block.type != "fallback") continue;
    if (isText && block.text.empty()) continue;
    if (!out.empty()) out += ',';
    if (isText || block.type == "thinking") {
      JsonDocument doc;
      doc["type"] = block.type;
      if (isText) {
        doc["text"] = block.text;
      } else {
        doc["thinking"] = block.text;
        doc["signature"] = block.signature;
      }
      // serializeJson() replaces a string's contents, so write to a temporary.
      std::string json;
      serializeJson(doc, json);
      out += json;
    } else {
      out += block.start;
    }
  }
  return out;
}

}  // namespace forkclaude

#endif
