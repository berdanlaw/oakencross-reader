#include "ClaudeRequest.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif

namespace forkclaude {

namespace {

void* reallocBuffer(void* old, const size_t size) {
#if defined(ESP_PLATFORM)
  return heap_caps_realloc(old, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return realloc(old, size);
#endif
}

void freeBuffer(void* buffer) {
#if defined(ESP_PLATFORM)
  heap_caps_free(buffer);
#else
  free(buffer);
#endif
}

// Length of a valid UTF-8 sequence at `p` (at most `left` bytes), or 0.
size_t validSequence(const unsigned char* p, const size_t left) {
  const unsigned char c = p[0];
  size_t length = 0;
  uint32_t min = 0;
  if (c >= 0xC2 && c <= 0xDF) {
    length = 2;
    min = 0x80;
  } else if (c >= 0xE0 && c <= 0xEF) {
    length = 3;
    min = 0x800;
  } else if (c >= 0xF0 && c <= 0xF4) {
    length = 4;
    min = 0x10000;
  } else {
    return 0;
  }
  if (length > left) return 0;
  uint32_t codepoint = c & (0x7F >> length);
  for (size_t i = 1; i < length; i++) {
    if ((p[i] & 0xC0) != 0x80) return 0;
    codepoint = (codepoint << 6) | (p[i] & 0x3F);
  }
  if (codepoint < min || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return 0;
  return length;
}

}  // namespace

TextBuffer::~TextBuffer() { release(); }

void TextBuffer::release() {
  if (buffer) freeBuffer(buffer);
  buffer = nullptr;
  used = 0;
  allocated = 0;
}

bool TextBuffer::reserve(const size_t capacity) {
  if (capacity <= allocated) return true;
  void* grown = reallocBuffer(buffer, capacity);
  if (!grown) return false;
  buffer = static_cast<char*>(grown);
  allocated = capacity;
  return true;
}

bool TextBuffer::grow(const size_t needed) {
  if (needed <= allocated) return true;
  // Fixed steps: a multi-megabyte body cannot afford a 1.5x copy, and small
  // steps let the allocator extend the block in place.
  constexpr size_t STEP = 256 * 1024;
  size_t next = allocated < STEP ? allocated * 2 : allocated + STEP;
  if (next < needed) next = needed;
  if (next < 4096) next = 4096;
  return reserve(next) || reserve(needed);
}

bool TextBuffer::append(const char* data, const size_t length) {
  if (length == 0) return true;
  if (!grow(used + length)) return false;
  memcpy(buffer + used, data, length);
  used += length;
  return true;
}

bool TextBuffer::append(const char* text) { return append(text, strlen(text)); }

bool TextBuffer::appendJsonEscaped(const char* data, const size_t length) {
  // Copy runs of plain bytes in one go; escape the rest.
  const auto* p = reinterpret_cast<const unsigned char*>(data);
  const auto* end = p + length;
  const unsigned char* run = p;
  const auto flushRun = [&](const unsigned char* upTo) {
    const bool ok = append(reinterpret_cast<const char*>(run), upTo - run);
    run = upTo;
    return ok;
  };
  while (p < end) {
    const unsigned char c = *p;
    if (c >= 0x20 && c != '"' && c != '\\' && c < 0x80) {
      p++;
      continue;
    }
    if (c >= 0x80) {
      const size_t n = validSequence(p, end - p);
      if (n) {
        p += n;
        continue;
      }
      if (!flushRun(p) || !append("\\ufffd", 6)) return false;
      run = ++p;
      continue;
    }
    if (!flushRun(p)) return false;
    char escaped[8];
    switch (c) {
      case '"':
        strcpy(escaped, "\\\"");
        break;
      case '\\':
        strcpy(escaped, "\\\\");
        break;
      case '\n':
        strcpy(escaped, "\\n");
        break;
      case '\r':
        strcpy(escaped, "\\r");
        break;
      case '\t':
        strcpy(escaped, "\\t");
        break;
      default:
        snprintf(escaped, sizeof(escaped), "\\u%04x", c);
    }
    if (!append(escaped)) return false;
    run = ++p;
  }
  return flushRun(p);
}

bool RequestWriter::begin(const RequestOptions& options, const char* system, const size_t systemLength) {
  cacheOneHour = options.cacheOneHour;
  firstBlock = true;
  char head[256];
  snprintf(head, sizeof(head), "{\"model\":\"");
  bool ok = out.append(head) && out.appendJsonEscaped(options.model, strlen(options.model));
  snprintf(head, sizeof(head), "\",\"max_tokens\":%u,\"stream\":true,\"output_config\":{\"effort\":\"%s\"},%s",
           static_cast<unsigned>(options.maxTokens), options.effort,
           options.fallbacks ? "\"fallbacks\":\"default\"," : "");
  ok = ok && out.append(head);
  // Top-level automatic caching covers the growing tail (AC-28).
  ok = ok && out.append("\"cache_control\":") && cacheControl();
  ok = ok && out.append(",\"system\":[{\"type\":\"text\",\"text\":\"") && out.appendJsonEscaped(system, systemLength);
  ok = ok && out.append("\"}],\"messages\":[{\"role\":\"user\",\"content\":[");
  return ok;
}

bool RequestWriter::cacheControl() {
  return out.append(cacheOneHour ? "{\"type\":\"ephemeral\",\"ttl\":\"1h\"}" : "{\"type\":\"ephemeral\"}");
}

bool RequestWriter::openBlock() {
  const bool ok = out.append(firstBlock ? "{\"type\":\"text\",\"text\":\"" : ",{\"type\":\"text\",\"text\":\"");
  firstBlock = false;
  return ok;
}

bool RequestWriter::closeBlock(const bool cacheBreakpoint) {
  if (!cacheBreakpoint) return out.append("\"}");
  return out.append("\",\"cache_control\":") && cacheControl() && out.append("}");
}

bool RequestWriter::endFirstMessage() { return out.append("]}"); }

bool RequestWriter::addUserTurn(const char* text, const size_t length) {
  return out.append(",{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"") &&
         out.appendJsonEscaped(text, length) && out.append("\"}]}");
}

bool RequestWriter::addAssistantTurn(const std::string& blocksJson) {
  return out.append(",{\"role\":\"assistant\",\"content\":[") && out.append(blocksJson.data(), blocksJson.size()) &&
         out.append("]}");
}

bool RequestWriter::finishForSend() {
  openLength = out.size();
  return out.append("]}");
}

void RequestWriter::unfinish() { out.truncate(openLength); }

}  // namespace forkclaude

#endif
