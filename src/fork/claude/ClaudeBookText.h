#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include "ClaudeRequest.h"
#include "ClaudeTextExtractor.h"

class Epub;
class Section;

namespace forkclaude {

// Where the reader is when Ask Claude opens (spec AC-10, AC-11, AC-12).
struct ReadingPosition {
  std::string bookPath;
  int spineIndex = 0;
  // TOC entry of the current page; later entries are not sent.
  int tocIndex = -1;
  // End of the current page, in the spine item's visible codepoints.
  uint32_t cut = TextExtractor::NO_CUT;
  // False when the end of the page is unknown: send text up to the chapter start.
  bool cutKnown = false;
  // A word on the page, to check that the text is cut where the reader's page ends.
  uint32_t probeOffset = TextExtractor::NO_CUT;
  std::string probeWord;
  std::string chapterTitle;
  int bookPercent = 0;
};

// What Ask Claude starts from. After a followed link the page on screen can
// be ahead of the reading position (notes); then the reader picks one.
struct AskStart {
  ReadingPosition reading;    // earliest of the shown page and the Back positions
  ReadingPosition shownPage;  // the page on screen
  bool askWhich = false;      // the two differ
};

// Fills the cut and the check word from page `page` of `section`.
void readPagePosition(Section& section, int page, ReadingPosition& position);
// Position at `page` of spine `spine`. Outside `section` (spine
// `sectionSpine`) the page end is unknown, so text stops at the chapter start.
ReadingPosition positionAt(const Epub& epub, Section& section, int sectionSpine, int spine, int page);
// Rough book percent at the start of a spine item, for notes headings.
int spineStartPercent(const Epub& epub, int spine);

// Writes the book's text into the first user message (spec 3.4, AC-27).
class BookTextWriter {
 public:
  // Called between spine items while text files are built: done, total.
  // Returning false stops the preparation.
  using Progress = bool (*)(void* context, int done, int total);

  struct Result {
    bool ok = false;
    bool usedChapterStart = false;      // AC-16 fallback
    bool leftOutEarlyChapters = false;  // AC-23
    size_t textBytes = 0;
  };

  BookTextWriter(Epub& epub, const ReadingPosition& position) : epub(epub), position(position) {}

  // Builds the per-spine text files that are missing. Run before writing.
  // False on a storage failure or when `progress` stops it.
  bool prepare(Progress progress, void* context);
  // Text the body will need, so the caller can reserve it in one piece.
  size_t estimatedBodyBytes() const;
  // Writes the intro, chapter blocks, and the closing question block.
  // `selectionOnPage`: the selection is on the page the text ends at.
  Result write(RequestWriter& writer, const std::string& selection, const std::string& question, bool selectionOnPage);

 private:
  std::string spinePath(int spine) const;
  std::string currentPath() const;
  bool ensureCacheDir();
  bool extractSpine(int spine, const std::string& path, uint32_t cut, bool& checkPassed, bool& parseFailed);
  void buildLabels();
  static bool copyFile(const std::string& path, RequestWriter& writer, size_t skip);
  bool writeBlock(RequestWriter& writer, int spine, const std::string& path, size_t skip, bool breakpoint);

  Epub& epub;
  const ReadingPosition& position;
  std::string dir;
  // Chapter titles per spine, up to the current one (AC-12, AC-22).
  struct LabelSpan {
    uint32_t start = 0;
    uint32_t length = 0;
  };
  std::string labelText;
  std::vector<LabelSpan> labelSpans;
  std::vector<uint32_t> textSizes;  // per earlier spine, bytes of its text file
  uint32_t currentSize = 0;
  bool currentUsable = false;
  int firstSpine = 0;      // earlier spines are left out (AC-23)
  size_t currentSkip = 0;  // bytes cut from the start of a huge single chapter
};

}  // namespace forkclaude

#endif
