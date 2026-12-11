#include "ClaudeTextExtractor.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <Epub/VisibleTextUtils.h>
#include <Epub/htmlEntities.h>
#include <Utf8.h>
#include <expat.h>
#include <strings.h>

#include <cctype>
#include <cstring>

namespace forkclaude {

namespace {

// Elements that end a line of output. Only the line breaks differ from the
// reader's layout; counting never depends on this list.
constexpr const char* BREAK_TAGS[] = {
    "p",       "div", "br",      "li",    "ul",     "ol",     "blockquote", "pre",        "figure", "h1",
    "h2",      "h3",  "h4",      "h5",    "h6",     "hr",     "tr",         "table",      "dt",     "dd",
    "section", "nav", "article", "aside", "header", "footer", "caption",    "figcaption", "address"};

bool isBreakTag(const char* name) {
  for (const char* tag : BREAK_TAGS) {
    if (strcasecmp(name, tag) == 0) return true;
  }
  return false;
}

bool isCellTag(const char* name) { return strcasecmp(name, "td") == 0 || strcasecmp(name, "th") == 0; }

bool containsWord(const char* value, const char* word) {
  const size_t length = strlen(word);
  for (const char* p = value; (p = strstr(p, word)) != nullptr; p += length) {
    const bool startOk = p == value || p[-1] == ' ';
    const bool endOk = p[length] == '\0' || p[length] == ' ';
    if (startOk && endOk) return true;
  }
  return false;
}

// Text the reader skips but still counts: hidden elements, page-break markers
// and ruby readings. Leaving it out keeps page numbers out of the prose.
bool isSuppressed(const char* name, const char** atts) {
  if (strcasecmp(name, "rt") == 0) return true;
  for (int i = 0; atts && atts[i]; i += 2) {
    const char* key = atts[i];
    const char* value = atts[i + 1] ? atts[i + 1] : "";
    if (strcmp(key, "hidden") == 0) return true;
    if (strcmp(key, "epub:type") == 0 && containsWord(value, "pagebreak")) return true;
    if (strcmp(key, "role") == 0 && strcmp(value, "doc-pagebreak") == 0) return true;
  }
  return false;
}

bool isSpace(const uint32_t codepoint) {
  return codepoint == ' ' || codepoint == '\t' || codepoint == '\r' || codepoint == '\n' || codepoint == 0x00A0 ||
         codepoint == 0x202F;
}

}  // namespace

TextExtractor::TextExtractor(const Sink sink, void* context, const uint32_t cut)
    : sink(sink), context(context), cut(cut) {}

TextExtractor::~TextExtractor() {
  if (parser) XML_ParserFree(parser);
}

void TextExtractor::setProbe(const uint32_t offset, const uint16_t length) {
  probeOffset = offset;
  probeLength = length;
  probe.clear();
}

bool TextExtractor::begin() {
  parser = XML_ParserCreate(nullptr);
  if (!parser) return false;
  // Same handlers as ChapterHtmlSlimParser, so entities count the same way.
  XML_SetDefaultHandlerExpand(parser, defaultHandlerExpand);
  XML_SetUserData(parser, this);
  XML_SetElementHandler(parser, startElement, endElement);
  XML_SetCharacterDataHandler(parser, characterData);
  return true;
}

bool TextExtractor::feed(const char* data, const size_t length, const bool last) {
  if (!parser) return false;
  if (!stopped && XML_Parse(parser, data, static_cast<int>(length), last ? XML_TRUE : XML_FALSE) == XML_STATUS_ERROR) {
    // stop() ends the parse with XML_ERROR_ABORTED; the reader also accepts
    // junk after </html>.
    if (XML_GetErrorCode(parser) != XML_ERROR_ABORTED && !htmlEnded) failed = true;
    stopped = true;
  }
  if (sinkFailed) return false;
  if (last || stopped) return flush();
  return true;
}

void TextExtractor::stop() {
  if (stopped) return;
  stopped = true;
  XML_StopParser(parser, XML_FALSE);
}

void TextExtractor::startElement(void* user, const char* name, const char** atts) {
  auto* self = static_cast<TextExtractor*>(user);
  // Counting rules from ChapterHtmlSlimParser::startElement.
  if (strcasecmp(name, "body") == 0) self->insideBody = true;
  if (self->insideBody && (self->nonVisibleDepth > 0 || VisibleTextUtils::isNonVisibleElement(name))) {
    self->nonVisibleDepth++;
  }

  self->depth++;
  if (self->suppressUntilDepth == INT32_MAX && isSuppressed(name, atts)) self->suppressUntilDepth = self->depth;
  if (isBreakTag(name)) {
    self->pendingBreak = true;
  } else if (isCellTag(name)) {
    self->pendingSpace = true;
  }
}

void TextExtractor::endElement(void* user, const char* name) {
  auto* self = static_cast<TextExtractor*>(user);
  // Counting rules from ChapterHtmlSlimParser::endElement.
  if (self->nonVisibleDepth > 0) self->nonVisibleDepth--;
  if (strcmp(name, "body") == 0) self->insideBody = false;
  if (strcmp(name, "html") == 0) self->htmlEnded = true;

  if (self->depth == self->suppressUntilDepth) self->suppressUntilDepth = INT32_MAX;
  self->depth--;
  if (isBreakTag(name)) {
    self->pendingBreak = true;
  } else if (isCellTag(name)) {
    self->pendingSpace = true;
  }
}

void TextExtractor::characterData(void* user, const char* text, const int length) {
  static_cast<TextExtractor*>(user)->onText(text, length);
}

// Copy of ChapterHtmlSlimParser::defaultHandlerExpand.
void TextExtractor::defaultHandlerExpand(void* user, const char* text, const int length) {
  if (length >= 3 && text[0] == '&' && text[length - 1] == ';') {
    const char* value = lookupHtmlEntity(text, static_cast<size_t>(length));
    if (value) {
      characterData(user, value, static_cast<int>(strlen(value)));
    } else {
      characterData(user, text, length);
    }
  }
}

void TextExtractor::onText(const char* text, const int length) {
  if (stopped || !insideBody || nonVisibleDepth != 0) return;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  const auto* end = p + length;
  while (p < end) {
    if (cut != NO_CUT && count >= cut) {
      stop();
      return;
    }
    const unsigned char* start = p;
    const uint32_t codepoint = utf8NextCodepoint(&p);
    if (p == start) p++;  // a NUL does not advance; expat never sends one
    if (p > end) p = end;
    if (probeOffset != NO_CUT && count >= probeOffset && count < probeOffset + probeLength) {
      probe.append(reinterpret_cast<const char*>(start), p - start);
    }
    if (suppressUntilDepth == INT32_MAX) emitCodepoint(start, p - start, codepoint);
    count++;
  }
}

void TextExtractor::emitCodepoint(const unsigned char* bytes, const size_t length, const uint32_t codepoint) {
  if (isSpace(codepoint)) {
    pendingSpace = true;
    return;
  }
  if (codepoint == 0xFEFF || codepoint == 0x00AD) return;  // BOM, soft hyphen
  if (wroteText) {
    if (pendingBreak) {
      put("\n", 1);
    } else if (pendingSpace) {
      put(" ", 1);
    }
  }
  pendingBreak = false;
  pendingSpace = false;
  wroteText = true;
  put(reinterpret_cast<const char*>(bytes), length);
}

bool TextExtractor::put(const char* data, const size_t length) {
  if (sinkFailed) return false;
  if (outLength + length > OUT_CAP && !flush()) return false;
  memcpy(out + outLength, data, length);
  outLength += length;
  return true;
}

bool TextExtractor::flush() {
  if (sinkFailed) return false;
  if (outLength == 0) return true;
  if (!sink(context, out, outLength)) {
    sinkFailed = true;
    stop();
    return false;
  }
  written += outLength;
  outLength = 0;
  return true;
}

bool probeMatchesWord(const std::string& source, const char* word) {
  const auto normalize = [](const char* text, const size_t length, std::string& out) {
    for (size_t i = 0; i < length; i++) {
      const unsigned char c = static_cast<unsigned char>(text[i]);
      if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    }
  };
  std::string expected;
  std::string actual;
  normalize(word, strlen(word), expected);
  normalize(source.data(), source.size(), actual);
  if (!expected.empty()) {
    return actual.compare(0, expected.size(), expected) == 0;
  }
  // No ASCII letters: compare the first codepoint after leading spaces.
  const auto* w = reinterpret_cast<const unsigned char*>(word);
  const auto* s = reinterpret_cast<const unsigned char*>(source.c_str());
  while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
  return *w == '\0' || utf8NextCodepoint(&w) == utf8NextCodepoint(&s);
}

bool SourceWordFilter::accept(const uint32_t start, const char* text) {
  const size_t length = strlen(text);
  // ChapterHtmlSlimParser writes alt text as "[Image: <alt>]", all at one offset.
  if (strncmp(text, "[Image:", 7) == 0) altStart = start;
  if (altStart != UINT32_MAX) {
    if (start != altStart) {
      altStart = UINT32_MAX;
    } else {
      if (length && text[length - 1] == ']') altStart = UINT32_MAX;
      return false;
    }
  }
  if (strcmp(text, "\xE2\x80\xA2") == 0) return false;  // bullet
  // Ordered list marker "<n>."
  if (length >= 2 && text[length - 1] == '.') {
    bool digits = true;
    for (size_t i = 0; i + 1 < length; i++) digits = digits && std::isdigit(static_cast<unsigned char>(text[i]));
    if (digits) return false;
  }
  return true;
}

}  // namespace forkclaude

#endif
