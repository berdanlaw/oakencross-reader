#include <Epub/Page.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "src/clippings/ClippingText.h"
#include "src/fork/claude/ClaudeTextExtractor.h"
#include "test/ScopedTempDir.h"

#define class struct
#define private public
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#undef private
#undef class

namespace {

using forkclaude::TextExtractor;

constexpr char DOCTYPE[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" \"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">\n";

struct Word {
  uint32_t start;
  uint32_t end;
  std::string text;
};

struct LaidPage {
  uint32_t offset;
  std::vector<Word> words;
};

struct Extracted {
  std::string text;
  uint32_t count = 0;
  bool failed = false;
  std::string probe;
};

bool appendTo(void* context, const char* data, const size_t length) {
  static_cast<std::string*>(context)->append(data, length);
  return true;
}

Extracted extract(const std::string& html, const uint32_t cut = TextExtractor::NO_CUT,
                  const uint32_t probeAt = TextExtractor::NO_CUT, const uint16_t probeLength = 0,
                  const size_t chunk = SIZE_MAX) {
  Extracted result;
  TextExtractor extractor(appendTo, &result.text, cut);
  if (probeAt != TextExtractor::NO_CUT) extractor.setProbe(probeAt, probeLength);
  EXPECT_TRUE(extractor.begin());
  for (size_t at = 0; at < html.size();) {
    const size_t n = std::min(chunk, html.size() - at);
    EXPECT_TRUE(extractor.feed(html.data() + at, n, at + n == html.size()));
    at += n;
  }
  result.count = extractor.visibleCount();
  result.failed = extractor.parseFailed();
  result.probe = extractor.probeText();
  return result;
}

std::vector<std::string> tokens(const std::string& text) {
  static const std::regex token("w[0-9]{4}");
  std::vector<std::string> out;
  for (auto it = std::sregex_iterator(text.begin(), text.end(), token); it != std::sregex_iterator(); ++it) {
    out.push_back(it->str());
  }
  return out;
}

std::string numberedWord(const int n) {
  char word[8];
  snprintf(word, sizeof(word), "w%04d", n);
  return word;
}

// Many short paragraphs of unique tokens with the markup a novel uses.
std::string richChapter() {
  std::string html = DOCTYPE;
  html +=
      "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Chapter title</title>"
      "<style>p { margin: 0 }</style></head>\r\n<body>\r\n<h1>Chapter&nbsp;One</h1>\r\n";
  int n = 1;
  for (int p = 0; p < 40; p++) {
    html += "  <p class=\"x\">";
    for (int w = 0; w < 9; w++) {
      const std::string word = numberedWord(n++);
      switch ((p + w) % 7) {
        case 0:
          html += "<b>" + word + "</b> ";
          break;
        case 1:
          html += "&#8220;" + word + "&#8221; ";
          break;
        case 2:
          html += word + "&nbsp;&mdash; ";
          break;
        case 3:
          html += "<i>caf\xC3\xA9</i> " + word + " ";
          break;
        case 4:
          html += word + "<br/>\r\n";
          break;
        default:
          html += word + " &amp; ";
      }
    }
    html += "</p>\r\n";
    if (p % 10 == 3) html += "<span epub:type=\"pagebreak\" id=\"p12\">12</span>";
    if (p % 10 == 5) html += "<script>var hidden = 1;</script><p hidden=\"hidden\">secret text</p>";
    if (p % 10 == 7) html += "<ul><li>" + numberedWord(n++) + "</li><li>" + numberedWord(n++) + "</li></ul>";
    if (p % 10 == 9) {
      html += "<table><tr><td>" + numberedWord(n++) + "</td><td>" + numberedWord(n++) + "</td></tr></table>";
    }
  }
  html += "<p><img src=\"x.png\" alt=\"Picture alt text\"/>" + numberedWord(n++) + "</p>\r\n</body></html>\r\n";
  return html;
}

std::string plainChapter() {
  std::string html = "<html><body>";
  int n = 1;
  for (int p = 0; p < 30; p++) {
    html += "<p>";
    for (int w = 0; w < 12; w++) html += numberedWord(n++) + " ";
    html += "</p>\n";
  }
  return html + "</body></html>";
}

class ClaudeTextExtractorTest : public ::testing::TestWithParam<std::string (*)()> {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{"/tmp"};
  // A short viewport, so a chapter spans many pages.
  ChapterHtmlSlimParser parser{nullptr, filepath, renderer, 0,  1.0f, false, 0,  480,     160,       false,
                               false,   {},       true,     "", "",   0,     {}, nullptr, &cssParser};

  void SetUp() override { parser.currentTextBlock = std::make_unique<ParsedText>(); }

  std::vector<LaidPage> layout(const std::string& html, uint32_t& total) {
    const ScopedTempDir dir;
    filepath = (dir.path() / "chapter.xhtml").string();
    {
      std::ofstream file(filepath, std::ios::binary);
      file << html;
    }
    std::vector<LaidPage> pages;
    parser.completePageFn = [&](std::unique_ptr<Page> page, uint16_t, uint16_t, const uint32_t offset) {
      LaidPage laid{offset, {}};
      forkclaude::SourceWordFilter filter;
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto* block = static_cast<const PageLine&>(*element).getBlock();
        for (uint16_t i = 0; block && i < block->wordCount(); ++i) {
          const auto range = block->wordSourceRange(i);
          if (range.start == UINT32_MAX || !clippingText::hasVisibleText(block->wordText(i))) continue;
          if (!filter.accept(range.start, block->wordText(i))) continue;
          laid.words.push_back({range.start, range.end, block->wordText(i)});
        }
      }
      pages.push_back(std::move(laid));
    };
    parser.paragraphIndentSpaces = 0;
    EXPECT_TRUE(parser.parseAndBuildPages());
    total = parser.visibleTextOffset;
    return pages;
  }
};

TEST_P(ClaudeTextExtractorTest, CountsLikeTheReader) {
  const std::string html = GetParam()();
  uint32_t total = 0;
  const auto pages = layout(html, total);
  ASSERT_GT(pages.size(), 5u);
  const Extracted all = extract(html);
  EXPECT_FALSE(all.failed);
  EXPECT_EQ(all.count, total);
}

TEST_P(ClaudeTextExtractorTest, EveryLaidOutWordIsAtItsOffset) {
  const std::string html = GetParam()();
  uint32_t total = 0;
  for (const auto& page : layout(html, total)) {
    for (const auto& word : page.words) {
      const Extracted probe = extract(html, TextExtractor::NO_CUT, word.start, word.end - word.start + 2);
      EXPECT_TRUE(forkclaude::probeMatchesWord(probe.probe, word.text.c_str()))
          << "word '" << word.text << "' at " << word.start << "-" << word.end << " read '" << probe.probe << "'";
    }
  }
}

TEST_P(ClaudeTextExtractorTest, CutAtPageEndKeepsExactlyThatPagesWords) {
  const std::string html = GetParam()();
  uint32_t total = 0;
  const auto pages = layout(html, total);
  std::vector<Word> allWords;
  for (const auto& page : pages) allWords.insert(allWords.end(), page.words.begin(), page.words.end());

  for (size_t p = 0; p < pages.size(); p++) {
    if (pages[p].words.empty()) continue;
    uint32_t cut = 0;
    for (const auto& word : pages[p].words) cut = std::max(cut, word.end);
    // Same cut the reader takes when the next page is known.
    if (p + 1 < pages.size()) EXPECT_LE(cut, pages[p + 1].offset);

    std::vector<std::string> expected;
    for (const auto& word : allWords) {
      if (word.start < cut) {
        for (auto& t : tokens(word.text)) expected.push_back(t);
      }
    }
    const Extracted upTo = extract(html, cut);
    EXPECT_EQ(tokens(upTo.text), expected) << "page " << p << " cut " << cut;
  }
}

TEST_P(ClaudeTextExtractorTest, SplitFeedingGivesTheSameText) {
  const std::string html = GetParam()();
  const Extracted whole = extract(html);
  for (const size_t chunk : {size_t{1}, size_t{7}, size_t{1000}}) {
    const Extracted split = extract(html, TextExtractor::NO_CUT, TextExtractor::NO_CUT, 0, chunk);
    EXPECT_EQ(split.text, whole.text);
    EXPECT_EQ(split.count, whole.count);
  }
}

INSTANTIATE_TEST_SUITE_P(Chapters, ClaudeTextExtractorTest, ::testing::Values(&plainChapter, &richChapter));

TEST(ClaudeTextExtractor, WritesReadableTextWithoutHiddenParts) {
  const std::string html = std::string(DOCTYPE) +
                           "<html><head><title>T</title><style>b{}</style></head><body>"
                           "<h2>Part&nbsp;One</h2>\n<p>He said &#8220;hi&#8221;\n   to her.</p>"
                           "<p>Fish &amp; chips<br/>tonight</p><script>x()</script>"
                           "<span epub:type=\"pagebreak\">7</span><div hidden=\"\">gone</div>"
                           "<p><img alt=\"a picture\" src=\"a.png\"/>End<rt>reading</rt>.</p></body></html>";
  const Extracted out = extract(html);
  EXPECT_FALSE(out.failed);
  EXPECT_EQ(out.text, "Part One\nHe said \xE2\x80\x9Chi\xE2\x80\x9D to her.\nFish & chips\ntonight\nEnd.");
}

TEST(ClaudeTextExtractor, MalformedItemStopsAndReports) {
  const Extracted out = extract("<html><body><p>one two</b></p></body></html>");
  EXPECT_TRUE(out.failed);
  EXPECT_EQ(out.text, "one two");
}

TEST(ClaudeTextExtractor, JunkAfterHtmlIsIgnoredLikeTheReader) {
  const Extracted out = extract("<html><body><p>one</p></body></html><junk");
  EXPECT_FALSE(out.failed);
  EXPECT_EQ(out.text, "one");
}

TEST(ClaudeTextExtractor, ProbeComparison) {
  EXPECT_TRUE(forkclaude::probeMatchesWord("\xE2\x80\x9CHello, there", "Hello,"));
  EXPECT_TRUE(forkclaude::probeMatchesWord("ing on", "ing"));
  EXPECT_TRUE(
      forkclaude::probeMatchesWord("hy\xC2\xAD"
                                   "phen",
                                   "hyphen"));
  EXPECT_FALSE(forkclaude::probeMatchesWord("world", "hello"));
  EXPECT_TRUE(forkclaude::probeMatchesWord("\xE6\x97\xA5\xE6\x9C\xAC", "\xE6\x97\xA5"));
  EXPECT_FALSE(forkclaude::probeMatchesWord("\xE6\x9C\xAC", "\xE6\x97\xA5"));
}

TEST(ClaudeTextExtractor, FilterDropsMarkersAndAltText) {
  forkclaude::SourceWordFilter filter;
  EXPECT_FALSE(filter.accept(10, "\xE2\x80\xA2"));
  EXPECT_TRUE(filter.accept(10, "Apples"));
  EXPECT_FALSE(filter.accept(20, "12."));
  EXPECT_TRUE(filter.accept(20, "pears."));
  EXPECT_FALSE(filter.accept(30, "[Image:"));
  EXPECT_FALSE(filter.accept(30, "a"));
  EXPECT_FALSE(filter.accept(30, "cat]"));
  EXPECT_TRUE(filter.accept(30, "After"));
}

}  // namespace
