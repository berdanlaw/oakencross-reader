#include "ClaudeBookText.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/Section.h>
#include <Epub/blocks/TextBlock.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Print.h>
#include <Utf8.h>

#include <cstring>
#include <numeric>
#include <optional>

#include "clippings/ClippingText.h"

namespace forkclaude {

namespace {

// Bump when the text format changes, so old per-spine files are rebuilt.
constexpr char FORMAT[] = "1";
// Spec AC-23: about 800,000 tokens, at roughly 4 bytes of text per token.
constexpr size_t TEXT_BYTE_CAP = 800000UL * 4;
constexpr size_t COPY_CHUNK = 4096;
constexpr uint16_t PROBE_SLACK = 4;

class ExtractorPrint final : public Print {
 public:
  explicit ExtractorPrint(TextExtractor& extractor) : extractor(extractor) {}
  size_t write(const uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* data, const size_t length) override {
    if (!ok) return 0;
    ok = extractor.feed(reinterpret_cast<const char*>(data), length, false);
    return ok ? length : 0;
  }
  bool ok = true;

 private:
  TextExtractor& extractor;
};

bool writeToFile(void* context, const char* data, const size_t length) {
  return static_cast<HalFile*>(context)->write(data, length) == length;
}

// One directory lookup: false when the file does not exist.
bool openSize(const std::string& path, uint32_t& size) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return false;
  size = file.size();
  file.close();
  return true;
}

// Bytes at the end of `data` that start a UTF-8 character it does not finish.
int incompleteTail(const char* data, const int length) {
  int i = length - 1;
  int continuation = 0;
  while (i >= 0 && continuation < 3 && (static_cast<unsigned char>(data[i]) & 0xC0) == 0x80) {
    i--;
    continuation++;
  }
  if (i < 0) return 0;
  const unsigned char lead = static_cast<unsigned char>(data[i]);
  const int needed = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
  return needed > continuation + 1 ? continuation + 1 : 0;
}

size_t codepointCount(const char* text) {
  size_t count = 0;
  for (const auto* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
    if ((*p & 0xC0) != 0x80) count++;
  }
  return count;
}

}  // namespace

namespace {

// Words of one laid-out page that come from the book's text.
struct PageWords {
  bool any = false;
  uint32_t maxEnd = 0;
  uint32_t probeStart = 0;
  std::string probeWord;
};

// `limit`: only words starting before it may serve as the check word.
void scanPage(const Page& page, const std::optional<uint32_t>& limit, PageWords& words) {
  SourceWordFilter filter;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const TextBlock* block = static_cast<const PageLine&>(*element).getBlock();
    if (!block || !block->valid()) continue;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const auto range = block->wordSourceRange(i);
      const char* text = block->wordText(i);
      if (range.start == UINT32_MAX || range.end == UINT32_MAX || !clippingText::hasVisibleText(text)) continue;
      if (!filter.accept(range.start, text)) continue;
      if (range.end > words.maxEnd) words.maxEnd = range.end;
      if ((!limit || range.start < *limit) && (!words.any || range.start >= words.probeStart)) {
        words.probeStart = range.start;
        words.probeWord = text;
        words.any = true;
      }
    }
  }
}

}  // namespace

void readPagePosition(Section& section, const int page, ReadingPosition& position) {
  position.cutKnown = false;
  position.cut = TextExtractor::NO_CUT;
  position.probeOffset = TextExtractor::NO_CUT;
  position.probeWord.clear();

  const auto next = section.getVisibleTextOffsetForPage(static_cast<uint16_t>(page + 1));
  const bool lastPage = !section.isBuilding() && !section.isPartial() && page + 1 >= section.pageCount;
  PageWords words;
  if (auto loaded = section.loadPage(page)) scanPage(*loaded, next, words);

  if (next) {
    position.cut = *next;
  } else if (lastPage) {
    position.cut = TextExtractor::NO_CUT;
  } else if (words.any) {
    // The next page is not laid out yet: end after this page's last word.
    position.cut = words.maxEnd;
  } else {
    LOG_INF("CLAUDE", "Page end unknown (page %d of %u)", page, static_cast<unsigned>(section.pageCount));
    return;
  }
  // AC-16 needs a word to check the cut against; an image page borrows the
  // previous page's last word.
  if (!words.any && page > 0) {
    if (auto previous = section.loadPage(page - 1)) scanPage(*previous, next, words);
  }
  if (!words.any) {
    LOG_INF("CLAUDE", "No word to check the cut on page %d", page);
    return;
  }
  position.cutKnown = true;
  position.probeOffset = words.probeStart;
  position.probeWord = std::move(words.probeWord);
}

ReadingPosition positionAt(const Epub& epub, Section& section, const int sectionSpine, const int spine,
                           const int page) {
  ReadingPosition position;
  position.bookPath = epub.getPath();
  position.spineIndex = spine;
  if (spine == sectionSpine) {
    position.tocIndex = section.getTocIndexForPage(page);
    readPagePosition(section, page, position);
  } else {
    position.tocIndex = epub.getTocIndexForSpineIndex(spine);
  }
  if (position.tocIndex >= 0) position.chapterTitle = epub.getTocItem(position.tocIndex).title;
  position.bookPercent = spineStartPercent(epub, spine);
  return position;
}

int spineStartPercent(const Epub& epub, const int spine) {
  const int count = epub.getSpineItemsCount();
  if (spine <= 0 || spine >= count) return 0;
  const size_t total = epub.getCumulativeSpineItemSize(count - 1);
  const size_t before = epub.getCumulativeSpineItemSize(spine - 1);
  return total ? static_cast<int>(static_cast<uint64_t>(before) * 100 / total) : 0;
}

std::string BookTextWriter::spinePath(const int spine) const {
  return dir + "/spine_" + std::to_string(spine) + ".txt";
}

std::string BookTextWriter::currentPath() const { return dir + "/current.txt"; }

bool BookTextWriter::ensureCacheDir() {
  dir = epub.getCachePath() + "/claude";
  const std::string marker = dir + "/format";
  char stored[8] = {};
  {
    HalFile file = Storage.open(marker.c_str(), O_RDONLY);
    if (file) {
      file.read(stored, sizeof(stored) - 1);
      file.close();
    }
  }
  if (strcmp(stored, FORMAT) == 0) return true;
  if (Storage.exists(dir.c_str())) Storage.removeDir(dir.c_str());
  if (!Storage.mkdir(dir.c_str(), true)) {
    LOG_ERR("CLAUDE", "Could not create %s", dir.c_str());
    return false;
  }
  HalFile file;
  if (!Storage.openFileForWrite("CLAUDE", marker, file)) return false;
  const bool ok = file.write(FORMAT, strlen(FORMAT)) == strlen(FORMAT);
  file.close();
  return ok;
}

void BookTextWriter::buildLabels() {
  // One string for all labels keeps small allocations off the internal heap.
  labelText.clear();
  labelSpans.assign(position.spineIndex + 1, LabelSpan{});
  const int count = epub.getTocItemsCount();
  for (int k = 0; k < count; ++k) {
    const auto entry = epub.getTocItem(k);
    const int spine = entry.spineIndex;
    if (spine < 0 || spine > position.spineIndex || entry.title.empty()) continue;
    // Later chapters in the current spine item can be spoilers (AC-12).
    if (spine == position.spineIndex && k > position.tocIndex) continue;
    LabelSpan& span = labelSpans[spine];
    if (span.length == 0) {
      span.start = static_cast<uint32_t>(labelText.size());
      labelText += "Chapter: ";
    } else {
      if (span.start + span.length != labelText.size()) {
        // Not the last label written: move it to the end so it can grow.
        const std::string earlier = labelText.substr(span.start, span.length);
        span.start = static_cast<uint32_t>(labelText.size());
        labelText += earlier;
      }
      labelText += " / ";
    }
    labelText += entry.title;
    span.length = static_cast<uint32_t>(labelText.size()) - span.start;
  }
}

bool BookTextWriter::extractSpine(const int spine, const std::string& path, const uint32_t cut, bool& checkPassed,
                                  bool& parseFailed) {
  checkPassed = true;
  parseFailed = false;
  const std::string temp = path + ".tmp";
  HalFile out;
  if (!Storage.openFileForWrite("CLAUDE", temp, out)) return false;

  auto extractor = makeUniqueNoThrow<TextExtractor>(writeToFile, &out, cut);
  if (!extractor || !extractor->begin()) {
    LOG_ERR("CLAUDE", "OOM: text extractor");
    out.close();
    Storage.remove(temp.c_str());
    return false;
  }
  const bool probing = spine == position.spineIndex && position.probeOffset != TextExtractor::NO_CUT;
  if (probing) {
    extractor->setProbe(position.probeOffset,
                        static_cast<uint16_t>(codepointCount(position.probeWord.c_str()) + PROBE_SLACK));
  }

  bool ok = true;
  const std::string cached = epub.getCachePath() + "/html/" + std::to_string(spine) + ".html";
  HalFile html = Storage.open(cached.c_str(), O_RDONLY);
  if (html) {
    // The reader keeps the item's XHTML once it has laid it out.
    auto chunk = makeUniqueNoThrow<char[]>(COPY_CHUNK);
    ok = static_cast<bool>(chunk);
    while (ok) {
      const int n = html.read(chunk.get(), COPY_CHUNK);
      if (n < 0) ok = false;
      if (n <= 0) break;
      ok = extractor->feed(chunk.get(), n, false);
      if (extractor->parseFailed() || extractor->cutReached()) break;
    }
    html.close();
  } else {
    ExtractorPrint print(*extractor);
    const bool streamed = epub.readItemContentsToStream(epub.getSpineItem(spine).href, print, COPY_CHUNK);
    ok = print.ok && (streamed || extractor->cutReached() || extractor->parseFailed());
  }
  ok = extractor->feed("", 0, true) && ok;
  out.close();

  parseFailed = extractor->parseFailed();
  if (probing) {
    checkPassed = probeMatchesWord(extractor->probeText(), position.probeWord.c_str());
    if (!checkPassed) {
      LOG_ERR("CLAUDE", "Cut check failed at %u: page word '%s', text '%s'",
              static_cast<unsigned>(position.probeOffset), position.probeWord.c_str(), extractor->probeText().c_str());
    }
  }
  if (parseFailed) LOG_ERR("CLAUDE", "Spine %d did not parse to the end", spine);
  if (!ok) {
    LOG_ERR("CLAUDE", "Extracting spine %d failed", spine);
    Storage.remove(temp.c_str());
    return false;
  }
  if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
  return Storage.rename(temp.c_str(), path.c_str());
}

bool BookTextWriter::prepare(const Progress progress, void* context) {
  // Spec AC-24, also enforced here so no entry point can skip it.
  if (epub.isProtected()) {
    LOG_ERR("CLAUDE", "Protected book: no text is sent");
    return false;
  }
  if (!ensureCacheDir()) return false;
  buildLabels();

  const int current = position.spineIndex;
  textSizes.assign(current, 0);
  for (int spine = 0; spine < current; ++spine) {
    if (progress && !progress(context, spine, current + 1)) return false;
    const std::string path = spinePath(spine);
    uint32_t size = 0;
    if (!openSize(path, size)) {
      bool checkPassed = true;
      bool parseFailed = false;
      // A malformed earlier chapter keeps the text read before the error.
      if (!extractSpine(spine, path, TextExtractor::NO_CUT, checkPassed, parseFailed)) return false;
      openSize(path, size);
    }
    textSizes[spine] = size;
  }
  if (progress && !progress(context, current, current + 1)) return false;

  currentUsable = false;
  currentSize = 0;
  if (position.cutKnown) {
    bool checkPassed = true;
    bool parseFailed = false;
    if (!extractSpine(current, currentPath(), position.cut, checkPassed, parseFailed)) return false;
    currentUsable = checkPassed && !parseFailed;
    if (currentUsable) openSize(currentPath(), currentSize);
  }

  // Spec AC-23: leave out the earliest chapters of a very long book.
  size_t total = std::accumulate(textSizes.begin(), textSizes.end(), static_cast<size_t>(currentSize));
  firstSpine = 0;
  while (total > TEXT_BYTE_CAP && firstSpine < current) total -= textSizes[firstSpine++];
  currentSkip = total > TEXT_BYTE_CAP ? total - TEXT_BYTE_CAP : 0;
  return true;
}

size_t BookTextWriter::estimatedBodyBytes() const {
  size_t text = currentSize;
  for (int spine = firstSpine; spine < position.spineIndex; ++spine) {
    text += textSizes[spine] + labelSpans[spine].length + 2;
  }
  // Escaped quotes and line breaks add a few percent; the rest is JSON framing.
  return text + text / 16 + 64 * 1024;
}

bool BookTextWriter::copyFile(const std::string& path, RequestWriter& writer, size_t skip) {
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return false;
  auto chunk = makeUniqueNoThrow<char[]>(COPY_CHUNK);
  if (!chunk) {
    file.close();
    return false;
  }
  if (skip) {
    // Start on a whole character.
    char c = 0;
    file.seek(skip);
    while (file.read(&c, 1) == 1 && (static_cast<unsigned char>(c) & 0xC0) == 0x80) {
    }
    file.seek(file.position() - 1);
  }
  bool ok = true;
  while (ok) {
    const int n = file.read(chunk.get(), COPY_CHUNK);
    if (n < 0) ok = false;
    if (n <= 0) break;
    // A chunk may end inside a character; carry that tail to the next read.
    const int tail = n == static_cast<int>(COPY_CHUNK) ? incompleteTail(chunk.get(), n) : 0;
    ok = writer.blockText(chunk.get(), n - tail);
    if (tail) file.seek(file.position() - tail);
  }
  file.close();
  return ok;
}

bool BookTextWriter::writeBlock(RequestWriter& writer, const int spine, const std::string& path, const size_t skip,
                                const bool breakpoint) {
  const LabelSpan& label = labelSpans[spine];
  bool ok = writer.openBlock();
  if (ok && label.length) {
    ok = writer.blockText(labelText.data() + label.start, label.length) && writer.blockText("\n\n", 2);
  }
  return ok && copyFile(path, writer, skip) && writer.closeBlock(breakpoint);
}

BookTextWriter::Result BookTextWriter::write(RequestWriter& writer, const std::string& selection,
                                             const std::string& question, const bool selectionOnPage) {
  Result result;
  result.usedChapterStart = !currentUsable;
  result.leftOutEarlyChapters = firstSpine > 0 || currentSkip > 0;

  std::string intro = "Book: " + epub.getTitle();
  if (!epub.getAuthor().empty()) intro += " by " + epub.getAuthor();
  intro += ".";
  if (!epub.getLanguage().empty()) intro += " Language: " + epub.getLanguage() + ".";
  intro += " The text below runs from the beginning of the book to the reader's current page.";
  if (result.leftOutEarlyChapters) intro += " The book is very long, so its earliest chapters are left out.";
  if (!writer.openBlock() || !writer.blockText(intro.data(), intro.size()) || !writer.closeBlock(false)) {
    return result;
  }

  // The explicit cache breakpoint goes on the last fully read chapter (AC-28).
  int lastFull = -1;
  for (int spine = firstSpine; spine < position.spineIndex; ++spine) {
    if (textSizes[spine] > 0) lastFull = spine;
  }
  for (int spine = firstSpine; spine < position.spineIndex; ++spine) {
    if (textSizes[spine] == 0) continue;
    if (!writeBlock(writer, spine, spinePath(spine), 0, spine == lastFull)) return result;
    result.textBytes += textSizes[spine];
  }
  if (currentUsable && currentSize > currentSkip) {
    if (!writeBlock(writer, position.spineIndex, currentPath(), currentSkip, false)) return result;
    result.textBytes += currentSize - currentSkip;
  }

  std::string closing = "[End of the text the reader has read so far.]\n\n";
  if (!selection.empty()) {
    closing += selectionOnPage ? "Selected passage (on the reader's current page):\n\""
                               : "Selected passage (on a page the reader opened through a link):\n\"";
    closing += selection + "\"\n\n";
  }
  closing += "Question: " + question;
  result.ok = writer.openBlock() && writer.blockText(closing.data(), closing.size()) && writer.closeBlock(false) &&
              writer.endFirstMessage();
  return result;
}

}  // namespace forkclaude

#endif
