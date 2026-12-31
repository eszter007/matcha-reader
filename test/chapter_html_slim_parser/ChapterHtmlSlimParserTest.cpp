#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/converters/ImageDimsProbe.h>
#include <Epub/parsers/XhtmlDoctype.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "src/activities/settings/TextSettingsPreview.h"
#include "src/clippings/ClippingText.h"
#include "src/util/ParagraphIndentMigration.h"
#include "test/ScopedTempDir.h"

// ChapterHtmlSlimParser.h and its own includes' STL dependencies, explicit here so the
// macro below never rewrites an as-yet-unincluded header's own `template <class T>` into
// invalid `template <struct T>` -- relying on transitive include order from gtest/Page.h
// would be fragile.
#define class struct
#define private public
#include "Epub/HtmlClassScan.h"
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#undef private
#undef class

// Per-line word data, refilled from the real TextBlocks after each DropCapTest layout. Global
// scope on purpose -- an extern inside the anonymous namespace would name a different symbol.
extern std::vector<std::vector<std::string>> stubLineWords;
extern std::vector<std::vector<int16_t>> stubLineXPos;

namespace {

bool plainPageNewFails = true;  // off where another object has the size of a Page

// The allocation that runs out of memory: 1 is the next one, 0 none. Counts every nothrow new, and a
// plain new of a Page.
int failingAllocation = 0;
int failuresInARow = 1;  // a second try after releasing the caches fails as well with 2

bool runsOutOfMemory() {
  static int failures = 0;
  if (failingAllocation == 0 || (failures == 0 && --failingAllocation > 0)) return false;
  failingAllocation = ++failures < failuresInARow ? 1 : 0;
  if (failingAllocation == 0) failures = 0;
  return true;
}

}  // namespace

// A failed plain new throws here and restarts the device.
void* operator new(const size_t size) {
  void* allocation =
      size == sizeof(Page) && plainPageNewFails && runsOutOfMemory() ? nullptr : std::malloc(size == 0 ? 1 : size);
  if (allocation == nullptr) throw std::bad_alloc();
  return allocation;
}
void* operator new(const size_t size, const std::nothrow_t&) noexcept {
  return runsOutOfMemory() ? nullptr : std::malloc(size == 0 ? 1 : size);
}
void* operator new[](const size_t size, const std::nothrow_t& tag) noexcept { return operator new(size, tag); }
void operator delete(void* allocation) noexcept { std::free(allocation); }
void operator delete(void* allocation, size_t) noexcept { std::free(allocation); }
void operator delete(void* allocation, const std::nothrow_t&) noexcept { std::free(allocation); }

namespace {

// Records one extracted line's words and x positions into the capture vectors.
void captureLine(const TextBlock& block) {
  std::vector<std::string> words;
  std::vector<int16_t> xpos;
  for (uint16_t i = 0; i < block.wordCount(); ++i) {
    words.emplace_back(block.wordText(i));
    xpos.push_back(block.wordXpos(i));
  }
  stubLineWords.push_back(std::move(words));
  stubLineXPos.push_back(std::move(xpos));
}

// This process's own folder: ctest runs each test as a process, and other test runs share the temp folder.
const std::filesystem::path& testDir() {
  static const ScopedTempDir dir;
  return dir.path();
}

std::string cssCacheDir() {
  const auto dir = testDir() / "chapter-html-slim-parser-test";
  std::filesystem::create_directories(dir);
  return dir.string();
}

class ChapterHtmlSlimParserTest : public ::testing::TestWithParam<const char*> {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{cssCacheDir()};
  ChapterHtmlSlimParser parser{nullptr,
                               filepath,
                               renderer,
                               0,
                               1.0f,
                               false,
                               0,
                               static_cast<uint16_t>(renderer.getScreenWidth()),
                               static_cast<uint16_t>(renderer.getScreenHeight()),
                               false,
                               false,
                               false,
                               {},
                               true,
                               "",
                               "",
                               0,
                               {},
                               nullptr,
                               &cssParser};

  void SetUp() override { parser.currentTextBlock = std::make_unique<ParsedText>(); }
  void TearDown() override { Epub::enableGifProbeForTest = false; }

  // Lays out a body fragment through the cached-page path and joins its words the way a
  // clipping does: '\n' at a paragraph start, ' ' across a source gap, nothing otherwise.
  std::string parseToParagraphText(const std::string& body) {
    const std::string html = "<html><body>" + body + "</body></html>";
    const std::string testId = std::to_string(std::hash<std::string>{}(html));
    const auto tempDir = testDir();
    filepath = (tempDir / ("crosspoint-clipping-paragraphs-" + testId + ".xhtml")).string();
    {
      HalFile file;
      EXPECT_TRUE(file.open(filepath.c_str(), "wb"));
      EXPECT_EQ(file.write(html.data(), html.size()), html.size());
    }
    const auto cachePath = (tempDir / ("crosspoint-clipping-paragraphs-" + testId + ".bin")).string();
    std::string selected;
    uint32_t previousEnd = 0;
    bool paragraphStartPending = false;
    parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
      {
        HalFile file;
        ASSERT_TRUE(file.open(cachePath.c_str(), "wb"));
        ASSERT_TRUE(page->serialize(file));
      }
      HalFile file;
      ASSERT_TRUE(file.open(cachePath.c_str(), "rb"));
      auto cached = Page::deserialize(file);
      ASSERT_NE(cached, nullptr);
      for (const auto& element : cached->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& block = *static_cast<const PageLine&>(*element).getBlock();
        for (uint16_t i = 0; i < block.wordCount(); ++i) {
          if (block.wordStartsParagraph(i)) paragraphStartPending = true;
          if (!clippingText::hasVisibleText(block.wordText(i))) continue;
          const auto range = block.wordSourceRange(i);
          const char separator = paragraphStartPending ? '\n' : range.start > previousEnd ? ' ' : '\0';
          ASSERT_TRUE(clippingText::append(selected, block.wordText(i), separator, 4096));
          paragraphStartPending = false;
          previousEnd = range.end;
        }
      }
      EXPECT_EQ(file.position(), file.size());
    };
    parser.paragraphIndentSpaces = 0;
    EXPECT_TRUE(parser.parseAndBuildPages());
    std::filesystem::remove(filepath);
    std::filesystem::remove(cachePath);
    return selected;
  }
};

TEST(ImageDimsProbe, ReadsBothGifSignaturesInFragmentedStreams) {
  for (const uint8_t version : {'7', '9'}) {
    const uint8_t header[] = {'G', 'I', 'F', '8', version, 'a', 0, 12, 2, 0};
    for (size_t split = 0; split <= sizeof(header); ++split) {
      ImageDimsProbe probe;
      probe.write(header, split);
      ImageDimensions dims{};
      EXPECT_EQ(probe.getDimensions(dims), split == sizeof(header));
      probe.write(header + split, sizeof(header) - split);
      ASSERT_TRUE(probe.getDimensions(dims));
      EXPECT_EQ(dims.width, 3072);
      EXPECT_EQ(dims.height, 2);
      EXPECT_EQ(probe.write(0), 0u);
    }
  }
}

TEST(ImageDimsProbe, RejectsInvalidGifHeadersAndDimensions) {
  const std::vector<std::vector<uint8_t>> headers = {
      {'G', 'I', 'F', '8', '8', 'a', 1, 0, 1, 0},   {'G', 'I', 'F', '8', '9', 'b', 1, 0, 1, 0},
      {'G', 'I', 'F', '8', '9', 'a', 0, 0, 1, 0},   {'G', 'I', 'F', '8', '9', 'a', 1, 0, 0, 0},
      {'G', 'I', 'F', '8', '9', 'a', 0, 128, 1, 0},
  };
  for (const auto& header : headers) {
    ImageDimsProbe probe;
    probe.write(header.data(), header.size());
    ImageDimensions dims{};
    EXPECT_FALSE(probe.getDimensions(dims));
  }
}

TEST(ImageDimsProbe, PreservesJpegAndPngDimensions) {
  const std::vector<std::vector<uint8_t>> headers = {
      {0xFF, 0xD8, 0xFF, 0xC0, 0, 17, 8, 0, 2, 0, 3},
      {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 3, 0, 0, 0, 2},
  };
  for (const auto& header : headers) {
    for (size_t split = 0; split <= header.size(); ++split) {
      ImageDimsProbe probe;
      probe.write(header.data(), split);
      probe.write(header.data() + split, header.size() - split);
      ImageDimensions dims{};
      ASSERT_TRUE(probe.getDimensions(dims));
      EXPECT_EQ(dims.width, 3);
      EXPECT_EQ(dims.height, 2);
    }
  }
}

TEST_F(ChapterHtmlSlimParserTest, StreamsGifDimensionsWithoutExtractingPayload) {
  parser.epub = std::make_shared<Epub>();
  parser.epub->imageBytes = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0};
  parser.imageRendering = 0;
  const auto imagePath = testDir() / "crosspoint-gif-probe-0.gif";
  std::filesystem::remove(imagePath);
  parser.imageBasePath = imagePath.string().substr(0, imagePath.string().size() - 5);
  Epub::enableGifProbeForTest = true;
  const char* attrs[] = {"src", "probe.gif", nullptr};
  ChapterHtmlReader::startElement(&parser.reader_, "body", nullptr);
  ChapterHtmlReader::startElement(&parser.reader_, "img", attrs);
  EXPECT_EQ(parser.epub->headerProbes, 1u);
  EXPECT_EQ(parser.epub->fullExtractions, 0u);
  EXPECT_FALSE(std::filesystem::exists(imagePath));
  std::filesystem::remove(imagePath);
}

TEST_F(ChapterHtmlSlimParserTest, RubySurvivesPartialParagraphExtraction) {
  ParsedText text;
  text.addWord("a", EpdFontFamily::REGULAR);
  text.addWord("b", EpdFontFamily::REGULAR);
  text.addWord("c", EpdFontFamily::REGULAR);
  text.setRubyForWordAt(2, "c");
  size_t lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 20,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        EXPECT_TRUE(line->getRubyTexts().empty());
      },
      false);
  EXPECT_EQ(lines, 1u);
  const size_t retainedWords = text.size();
  ASSERT_GT(retainedWords, 0u);
  ASSERT_LT(retainedWords, 3u);
  text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
    ++lines;
    ASSERT_EQ(line->getRubyTexts().size(), retainedWords);
    EXPECT_EQ(line->getRubyTexts().back(), "c");
    for (size_t i = 0; i + 1 < retainedWords; ++i) EXPECT_TRUE(line->getRubyTexts()[i].empty());
  });
  EXPECT_EQ(lines, 2u);
}

TEST_F(ChapterHtmlSlimParserTest, UnequalTableCellsAndRubySurvivePageBreaks) {
  parser.viewportWidth = 240;
  parser.viewportHeight = 32;
  parser.tableRowCells.reserve(2);
  std::multiset<std::string> expected;
  for (int column = 0; column < 2; ++column) {
    auto cell = std::make_unique<ParsedText>();
    for (int index = 0; index < (column == 0 ? 30 : 3); ++index) {
      const auto word = std::string(column == 0 ? "left" : "right") + std::to_string(index);
      expected.insert(word);
      cell->addWord(word, EpdFontFamily::REGULAR);
    }
    if (column == 0) cell->setRubyGroupAt(0, 2, "reading");
    parser.tableRowCells.push_back(std::move(cell));
  }
  std::multiset<std::string> actual;
  unsigned pages = 0;
  unsigned rubyLines = 0;
  auto inspect = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    ++pages;
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = *line.getBlock();
      ASSERT_TRUE(block.valid());
      EXPECT_LE(element->yPos + 16 + block.getRubyShift(12, ruby::HALF), parser.viewportHeight);
      rubyLines += block.hasRuby();
      for (uint16_t word = 0; word < block.wordCount(); ++word) actual.insert(block.wordText(word));
    }
  };
  parser.completePageFn = inspect;
  parser.finishTableRow();
  ASSERT_NE(parser.currentPage, nullptr);
  inspect(std::move(parser.currentPage), 0, 0, 0);
  EXPECT_GT(pages, 2u);
  EXPECT_EQ(rubyLines, 1u);
  EXPECT_EQ(actual, expected);
  for (const auto& lines : parser.tableCellLines) EXPECT_TRUE(lines.empty());
}

TEST_F(ChapterHtmlSlimParserTest, PageImageDeserializeRejectsMissingImageBlock) {
  const auto path = testDir() / "crosspoint-missing-image-cache.bin";
  {
    HalFile output;
    ASSERT_TRUE(output.open(path.c_str(), "wb"));
    const int16_t coordinates[] = {0, 0};
    output.write(coordinates, sizeof(coordinates));
  }
  HalFile input;
  ASSERT_TRUE(input.open(path.c_str(), "rb"));
  EXPECT_EQ(PageImage::deserialize(input), nullptr);
}

TEST_P(ChapterHtmlSlimParserTest, KeepsCssVerticalAlignAndInternalLinkMetadata) {
  const char* verticalAlign = GetParam();
  const char* expectedHref = "#note-target";
  const XML_Char* attributes[] = {"href", expectedHref, "style", verticalAlign, nullptr};

  ChapterHtmlReader::startElement(&parser.reader_, "a", attributes);
  const uint8_t linkId = parser.currentFootnoteLinkId;
  ASSERT_NE(linkId, 0u);
  ChapterHtmlReader::characterData(&parser.reader_, "1", 1);
  ChapterHtmlReader::endElement(&parser.reader_, "a");

  ASSERT_EQ(parser.currentTextBlock->size(), 1u);
  const auto style = parser.currentTextBlock->getWordStyleAt(0);
  const auto expectedStyle =
      std::string(verticalAlign).find("super") != std::string::npos ? EpdFontFamily::SUP : EpdFontFamily::SUB;
  EXPECT_NE(static_cast<uint8_t>(style) & static_cast<uint8_t>(expectedStyle), 0u);

  ASSERT_EQ(parser.pendingFootnotes.size(), 1u);
  const FootnoteEntry& footnote = parser.pendingFootnotes.front();
  EXPECT_EQ(footnote.href, expectedHref);
  ASSERT_EQ(parser.currentTextBlock->wordLinkIds.size(), 1u);
  EXPECT_EQ(parser.currentTextBlock->wordLinkIds.front(), linkId);
  EXPECT_TRUE(parser.currentTextBlock->linkTargetMatches(linkId, parser.currentReference));
}

TEST_F(ChapterHtmlSlimParserTest, TextAlignedToTheTopIsSuperscriptOnlyWhenSmall) {
  const auto isRaised = [&](const char* style) {
    const XML_Char* attributes[] = {"href", "#note", "style", style, nullptr};
    ChapterHtmlReader::startElement(&parser.reader_, "a", attributes);
    ChapterHtmlReader::characterData(&parser.reader_, "1", 1);
    ChapterHtmlReader::endElement(&parser.reader_, "a");
    return EpdFontFamily::isSup(parser.currentTextBlock->getWordStyleAt(parser.currentTextBlock->size() - 1));
  };
  EXPECT_TRUE(isRaised("vertical-align: text-top; font-size: 0.8em"));
  EXPECT_TRUE(isRaised("font-size: 70%; vertical-align: top !important"));
  EXPECT_TRUE(isRaised("vertical-align: top; font-size: small"));
  EXPECT_FALSE(isRaised("vertical-align: text-top"));
  EXPECT_FALSE(isRaised("vertical-align: top; font-size: 0.95em"));
  EXPECT_FALSE(isRaised("vertical-align: top; font-size: 3em"));
}

TEST_F(ChapterHtmlSlimParserTest, MarksReferencesToNotes) {
  const auto isNote = [&](std::vector<const XML_Char*> attributes, const char* text) {
    attributes.insert(attributes.end(), {"href", "#note", nullptr});
    ChapterHtmlReader::startElement(&parser.reader_, "a", attributes.data());
    ChapterHtmlReader::characterData(&parser.reader_, text, static_cast<int>(strlen(text)));
    ChapterHtmlReader::endElement(&parser.reader_, "a");
    return parser.currentTextBlock->linkTargets.back().note;
  };
  EXPECT_TRUE(isNote({"epub:type", "noteref"}, "1"));
  EXPECT_FALSE(isNote({}, "2"));
  EXPECT_TRUE(isNote({}, "[3]"));
  EXPECT_TRUE(isNote({"style", "vertical-align: super"}, "4"));
}

// Link text split across character-data calls keeps its inner space; brackets and outer
// whitespace are trimmed across the pieces.
TEST_F(ChapterHtmlSlimParserTest, FootnoteLabelKeepsSpacesAcrossTextPieces) {
  const auto label = [&](std::initializer_list<const char*> pieces) {
    parser.pendingFootnotes.clear();
    const XML_Char* attributes[] = {"href", "#note", nullptr};
    ChapterHtmlReader::startElement(&parser.reader_, "a", attributes);
    for (const char* piece : pieces) ChapterHtmlReader::characterData(&parser.reader_, piece, strlen(piece));
    ChapterHtmlReader::endElement(&parser.reader_, "a");
    return parser.pendingFootnotes.empty() ? std::string() : std::string(parser.pendingFootnotes.back().number);
  };
  EXPECT_EQ(label({"Chapter ", "II"}), "Chapter II");
  EXPECT_EQ(label({"Chapter", " ", "II"}), "Chapter II");
  EXPECT_EQ(label({"  [ 12 ", " ]  "}), "12");
  EXPECT_EQ(label({"turn  to\n256"}), "turn to 256");
}

INSTANTIATE_TEST_SUITE_P(CssVerticalAlign, ChapterHtmlSlimParserTest,
                         ::testing::Values("vertical-align: super", "vertical-align: sub"));

// parseToParagraphText() starts a line at each paragraph.
TEST_F(ChapterHtmlSlimParserTest, ASpanWithDisplayBlockHasLinesOfItsOwn) {
  const std::string b = "<span style=\"display:block\">";
  EXPECT_EQ(parseToParagraphText("<h1>" + b + "Kapitel 1</span>" + b + "Die Welt</span></h1><p>Text</p>"),
            "Kapitel 1\nDie Welt\nText");
}

TEST_F(ChapterHtmlSlimParserTest, TextAroundASpanWithDisplayBlockHasLinesOfItsOwn) {
  EXPECT_EQ(parseToParagraphText("<p>vor<b style=\"display:block\">Titel</b>nach <i>dem</i> Titel</p>"),
            "vor\nTitel\nnach dem Titel");
}

TEST_F(ChapterHtmlSlimParserTest, ALinkWithDisplayBlockHasLinesOfItsOwn) {
  EXPECT_EQ(parseToParagraphText("<h2><a href=\"#toc\" style=\"display:block\">Kapitel 1</a>Titel</h2>"),
            "Kapitel 1\nTitel");
}

TEST_F(ChapterHtmlSlimParserTest, AFloatedOrInlineSpanStaysInItsLine) {
  EXPECT_EQ(parseToParagraphText("<p><span style=\"display:block;float:left\">E</span>in "
                                 "<span style=\"display:inline\">Wo</span>rt</p>"),
            "Ein Wort");
}

TEST_F(ChapterHtmlSlimParserTest, ABlockSpanInATableCellStaysInTheCell) {
  EXPECT_EQ(parseToParagraphText("<table><tr><td><span style=\"display:block\">eins</span>zwei</td></tr></table>"),
            parseToParagraphText("<table><tr><td><span>eins</span>zwei</td></tr></table>"));
}

class ChapterHtmlSlimParserFrenchInversionTest : public ::testing::Test {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{cssCacheDir()};
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  std::unique_ptr<ChapterHtmlSlimParser> parser;

  void makeParser(const char* language) {
    epub->language = language;
    parser = std::make_unique<ChapterHtmlSlimParser>(
        epub, filepath, renderer, 0, 1.0f, false, 0, static_cast<uint16_t>(renderer.getScreenWidth()),
        static_cast<uint16_t>(renderer.getScreenHeight()), false, false, false,
        std::function<void(std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t)>{}, true, "", "", 0,
        std::vector<std::string>{}, std::function<void()>{}, &cssParser);
    parser->currentTextBlock = std::make_unique<ParsedText>(false);
  }

  // Feeds `text` and forces a flush, as if it were followed by whitespace.
  void feedWord(const char* text) {
    ChapterHtmlReader::characterData(&parser->reader_, text, static_cast<int>(strlen(text)));
    parser->flushPartWordBuffer();
  }
};

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, SplitsVerbAndPronoun) {
  makeParser("fr");
  feedWord("songeai-je");

  ASSERT_EQ(parser->currentTextBlock->size(), 3u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "songeai");
  EXPECT_EQ(parser->currentTextBlock->wordAt(1), "-");
  EXPECT_EQ(parser->currentTextBlock->wordAt(2), "je");
  // The connector and pronoun stay glued to the verb: no rendered gap, matching the source.
  EXPECT_TRUE(parser->currentTextBlock->wordContinues[1]);
  EXPECT_TRUE(parser->currentTextBlock->wordContinues[2]);
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, SplitsAroundEuphonicT) {
  makeParser("fr");
  feedWord("pense-t-il");

  ASSERT_EQ(parser->currentTextBlock->size(), 3u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "pense");
  EXPECT_EQ(parser->currentTextBlock->wordAt(1), "-t-");
  EXPECT_EQ(parser->currentTextBlock->wordAt(2), "il");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, SplitsAroundEuphonicTWhenUppercased) {
  makeParser("fr");
  // Simulates the buffer after a CSS text-transform: uppercase run has already applied --
  // the euphonic "-t-" check must fold case, not just match lowercase 't'.
  feedWord("PENSE-T-IL");

  ASSERT_EQ(parser->currentTextBlock->size(), 3u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "PENSE");
  EXPECT_EQ(parser->currentTextBlock->wordAt(1), "-T-");
  EXPECT_EQ(parser->currentTextBlock->wordAt(2), "IL");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, SplitsWithTrailingPunctuation) {
  makeParser("fr");
  // The tokenizer only splits on whitespace, so punctuation right after the inversion (a
  // comma before a dialogue tag, a question mark) stays glued to the buffered word.
  feedWord("songeai-je,");

  ASSERT_EQ(parser->currentTextBlock->size(), 3u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "songeai");
  EXPECT_EQ(parser->currentTextBlock->wordAt(1), "-");
  EXPECT_EQ(parser->currentTextBlock->wordAt(2), "je,");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, SplitsAroundEuphonicTWithTrailingPunctuation) {
  makeParser("fr");
  feedWord("pense-t-il?");

  ASSERT_EQ(parser->currentTextBlock->size(), 3u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "pense");
  EXPECT_EQ(parser->currentTextBlock->wordAt(1), "-t-");
  EXPECT_EQ(parser->currentTextBlock->wordAt(2), "il?");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, KeepsLexicalizedCompoundsWhole) {
  makeParser("fr");
  feedWord("rendez-vous");

  ASSERT_EQ(parser->currentTextBlock->size(), 1u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "rendez-vous");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, KeepsLexicalizedCompoundsWholeWithTrailingPunctuation) {
  makeParser("fr");
  feedWord("rendez-vous.");

  ASSERT_EQ(parser->currentTextBlock->size(), 1u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "rendez-vous.");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, KeepsSecondLexicalizedCompoundWhole) {
  makeParser("fr");
  // Would otherwise match the euphonic "-t-on" pattern (verb "dira" + pronoun "on").
  feedWord("qu'en-dira-t-on");

  ASSERT_EQ(parser->currentTextBlock->size(), 1u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "qu'en-dira-t-on");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, KeepsOrdinaryCompoundsWhole) {
  makeParser("fr");
  feedWord("grand-mère");

  ASSERT_EQ(parser->currentTextBlock->size(), 1u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "grand-mère");
}

TEST_F(ChapterHtmlSlimParserFrenchInversionTest, DoesNotSplitInNonFrenchBooks) {
  makeParser("en");
  feedWord("songeai-je");

  ASSERT_EQ(parser->currentTextBlock->size(), 1u);
  EXPECT_EQ(parser->currentTextBlock->wordAt(0), "songeai-je");
}

// Drop caps, end to end: a `::first-letter` font-size has to reach the layout, take the letter
// out of the flow, indent the lines beside the enlarged glyph and release the ones below it.
//
// Against the stub renderer (stubs/GfxRenderer.h): 16px lines, an 8x8 glyph ink box with
// top bearing 8, ascender 12, 4px spaces and an 8px advance per character.
class DropCapTest : public ::testing::Test {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{caseDir()};
  std::unique_ptr<ChapterHtmlSlimParser> parser;
  std::vector<std::unique_ptr<TextBlock>> lines;

  static constexpr int LINE_HEIGHT = 16;
  static constexpr int GLYPH_INK = 8;
  static constexpr int SPACE_WIDTH = 4;

  // Its own directory per test: ctest runs these as CONCURRENT PROCESSES (`ctest -j` in
  // ci.yml), so a shared stylesheet path lets one case read the CSS another just wrote.
  std::string caseDir() const {
    const auto dir =
        testDir() / ("matcha-dropcap-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    std::filesystem::create_directories(dir);
    return dir.string();
  }

  void makeParser(const std::string& css, const CssTextAlign alignment = CssTextAlign::Justify,
                  const bool embeddedStyle = true) {
    ASSERT_TRUE(loadCss(css));
    parser = std::make_unique<ChapterHtmlSlimParser>(
        nullptr, filepath, renderer, 0, 1.0f, false, static_cast<uint8_t>(alignment),
        static_cast<uint16_t>(renderer.getScreenWidth()), static_cast<uint16_t>(renderer.getScreenHeight()), false,
        false, false, std::function<void(std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t)>{}, embeddedStyle, "", "",
        0, std::vector<std::string>{}, std::function<void()>{}, &cssParser);
    parser->currentTextBlock = std::make_unique<ParsedText>(false);
    // The root entry beginParse() would have pushed: block elements read the enclosing style
    // off the top of this stack, and these tests drive startElement without a full parse.
    parser->blockStyleStack.push_back(BlockStyle{});
    stubLineWords.clear();
    stubLineXPos.clear();
  }

  bool loadCss(const std::string& css) {
    const auto path = std::filesystem::path(caseDir()) / "dropcap.css";
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (f == nullptr) return false;
    std::fwrite(css.data(), 1, css.size(), f);
    std::fclose(f);
    HalFile file;
    if (!file.open(path.string().c_str(), "rb")) return false;
    return cssParser.loadFromStream(file);
  }

  void openParagraph(const char* classAttr = nullptr) {
    if (classAttr != nullptr) {
      const XML_Char* attributes[] = {"class", classAttr, nullptr};
      ChapterHtmlReader::startElement(&parser->reader_, "p", attributes);
    } else {
      const XML_Char* attributes[] = {nullptr};
      ChapterHtmlReader::startElement(&parser->reader_, "p", attributes);
    }
  }

  void feedWord(const char* text) {
    ChapterHtmlReader::characterData(&parser->reader_, text, static_cast<int>(strlen(text)));
    parser->flushPartWordBuffer();
  }

  // `<span class="...">text</span>`, driven through the real element callbacks so the inline
  // drop cap claim and its release at the close tag both run.
  void feedSpan(const char* classAttr, const char* text) {
    const XML_Char* attributes[] = {"class", classAttr, nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "span", attributes);
    ChapterHtmlReader::characterData(&parser->reader_, text, static_cast<int>(strlen(text)));
    ChapterHtmlReader::endElement(&parser->reader_, "span");
  }

  // Enough words that the drop cap's lines fill and the paragraph runs past them.
  void feedParagraph(const size_t wordCount) {
    feedWord("Le");
    for (size_t i = 1; i < wordCount; ++i) feedWord("syndicat");
  }

  void layout(const float lineCompression = 1.0f) {
    parser->currentTextBlock->layoutAndExtractLines(
        renderer, 0, static_cast<uint16_t>(renderer.getScreenWidth()),
        [this](std::unique_ptr<TextBlock> line, uint32_t) { lines.push_back(std::move(line)); }, true, lineCompression);
    stubLineWords.clear();
    stubLineXPos.clear();
    for (const auto& line : lines) captureLine(*line);
  }
};

// A gaiji's text goes on in the word around it. A class that only starts with the same letters is an ordinary picture.
TEST_F(DropCapTest, AGaijiStaysInItsWord) {
  for (const auto& [classAttr, inWord] : {std::pair{"gaiji-line", true}, {"Gaiji", true}, {"gaijin", false}}) {
    makeParser("");
    lines.clear();
    openParagraph();
    ChapterHtmlReader::characterData(&parser->reader_, "a", 1);
    const XML_Char* attributes[] = {"class", classAttr, "alt", "X", nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "img", attributes);
    ChapterHtmlReader::endElement(&parser->reader_, "img");
    feedWord("b");
    layout();
    ASSERT_FALSE(stubLineWords.empty()) << classAttr;
    std::string line;
    for (const auto& part : stubLineWords[0]) line += part;
    EXPECT_EQ(line == "aXb", inWord) << classAttr << ": " << line;
  }
}

// The reserved column is N line ADVANCES tall, and the advance is the font's leading times the
// reader's line-spacing factor. Sizing the glyph against the raw leading made it taller than the
// lines it reserved, so its foot ran through the first full-width line below them.
TEST_F(DropCapTest, SizesTheLetterAgainstTheCompressedLineAdvance) {
  makeParser("p::first-letter { font-size: 300%; }\n");
  openParagraph();
  feedParagraph(60);
  layout(0.5f);
  ASSERT_GT(lines.size(), 4u);

  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.scale, (LINE_HEIGHT / 2 * 3) / GLYPH_INK);
}

TEST_F(DropCapTest, WrapsTheOpeningLinesAroundAnEnlargedFirstLetter) {
  makeParser("p::first-letter { font-size: 300%; }\n");
  openParagraph();
  ASSERT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 3u);

  feedParagraph(60);
  layout();
  ASSERT_GT(lines.size(), 4u);

  // 300% of a 16px line is three lines tall; an 8px-tall glyph magnified by whole pixels to
  // fill 48px is 6x, and the column it needs is that plus one space.
  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.cp, static_cast<uint32_t>('L'));
  EXPECT_EQ(cap.scale, (LINE_HEIGHT * 3) / GLYPH_INK);
  EXPECT_EQ(cap.inkLeft, 0);
  EXPECT_EQ(cap.inkTop, 4) << "the enlarged ink top should meet the line's own cap height";

  const int expectedIndent = GLYPH_INK * cap.scale + SPACE_WIDTH;
  ASSERT_GE(stubLineXPos.size(), 4u);
  for (size_t i = 0; i < 3; ++i) {
    ASSERT_FALSE(stubLineXPos[i].empty());
    EXPECT_EQ(stubLineXPos[i][0], expectedIndent) << "line " << i << " should clear the drop cap column";
  }
  // The fourth line has passed the enlarged letter and returns to the full column -- with no
  // first-line indent, which the drop cap's own opening line already stood in for.
  ASSERT_FALSE(stubLineXPos[3].empty());
  EXPECT_EQ(stubLineXPos[3][0], 0);

  // Only the first line draws it.
  for (size_t i = 1; i < lines.size(); ++i) {
    EXPECT_FALSE(lines[i]->getDropCap().present()) << "line " << i << " redraws the drop cap";
  }
}

// The CSS 2.1 one-colon spelling is what a good many EPUB toolchains emit -- often beside the
// two-colon one in the same stylesheet -- so it has to reach the layout the same way.
TEST_F(DropCapTest, AcceptsTheCss2OneColonSpelling) {
  makeParser("p.opener:first-letter { font-size: 300%; }\n");
  openParagraph("opener");
  ASSERT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 3u);

  feedParagraph(20);
  layout();
  ASSERT_FALSE(lines.empty());
  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.cp, static_cast<uint32_t>('L'));
}

// Plenty of books never write the pseudo-element at all: the initial is marked up as an enlarged
// span opening the paragraph (`class="lettrine"` / `class="let"` in French trade EPUBs). Sizing
// that span through the font ladder cannot produce a drop cap -- 270% of an 18pt reader font
// snaps back to the largest resident size, i.e. no change -- so it has to reach the same
// magnified-glyph path the pseudo-element takes.
TEST_F(DropCapTest, ClaimsADropCapFromAnEnlargedOpeningSpan) {
  makeParser(".let { font-size: 270%; }\n");
  parser->reader_.insideBody_ = true;
  openParagraph();
  feedSpan("let", "L");
  ASSERT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 3u);

  for (int i = 0; i < 40; ++i) feedWord("syndicat");
  layout();

  ASSERT_FALSE(lines.empty());
  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.cp, static_cast<uint32_t>('L'));
}

// An enlarged span holding a WORD is big text, not an initial. The count is unknowable when the
// span opens, so the claim is provisional and has to be given back at the close tag.
TEST_F(DropCapTest, ReleasesAnEnlargedOpeningSpanThatHoldsMoreThanOneLetter) {
  makeParser(".let { font-size: 270%; }\n");
  parser->reader_.insideBody_ = true;
  openParagraph();
  feedSpan("let", "Le");
  EXPECT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 0u);

  for (int i = 0; i < 40; ++i) feedWord("syndicat");
  layout();

  ASSERT_FALSE(lines.empty());
  EXPECT_FALSE(lines[0]->getDropCap().present());
}

// A paragraph does not have to open with the initial: a French chapter opens dialogue with an em
// dash and a no-break space, so both are already tokenized when the lettrine span arrives.
TEST_F(DropCapTest, ClaimsADropCapAfterTheEmDashAFrenchChapterOpensWith) {
  makeParser(".let { font-size: 270%; }\n");
  parser->reader_.insideBody_ = true;
  openParagraph();
  feedWord("\xE2\x80\x94");  // U+2014 em dash
  feedSpan("let", "L");
  ASSERT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 3u);

  for (int i = 0; i < 40; ++i) feedWord("syndicat");
  layout();

  ASSERT_FALSE(lines.empty());
  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.cp, static_cast<uint32_t>('L'));
  // The dash leaves the flow WITH the initial and is drawn at body size beside it. Left in the
  // text it would land to the right of the letter, since the flow starts past the column.
  EXPECT_EQ(cap.prefixCp, 0x2014u);
  ASSERT_FALSE(stubLineWords.empty());
  ASSERT_FALSE(stubLineWords[0].empty());
  EXPECT_EQ(stubLineWords[0][0], "syndicat") << "the dash should no longer be in the text flow";
  // The column holds the mark, a gap, the magnified glyph and the gap before the text.
  const int markAdvance = GLYPH_INK + SPACE_WIDTH;  // stub: one glyph advance per character
  ASSERT_FALSE(stubLineXPos.empty());
  ASSERT_FALSE(stubLineXPos[0].empty());
  EXPECT_EQ(stubLineXPos[0][0], markAdvance + GLYPH_INK * cap.scale + SPACE_WIDTH);
  EXPECT_EQ(cap.inkLeft, markAdvance) << "the enlarged letter should start after the mark";
}

// Mid-sentence emphasis must not blow its first letter up four lines tall. The word count alone
// cannot tell the two apart when the span opens, so the claim is provisional: prepareDropCap
// rejects it once it can see a LETTER sitting ahead of the initial.
TEST_F(DropCapTest, IgnoresAnEnlargedSpanThatIsNotTheParagraphOpening) {
  makeParser(".let { font-size: 270%; }\n");
  parser->reader_.insideBody_ = true;
  openParagraph();
  feedWord("Le");
  feedSpan("let", "S");

  for (int i = 0; i < 40; ++i) feedWord("syndicat");
  layout();

  ASSERT_FALSE(lines.empty());
  EXPECT_FALSE(lines[0]->getDropCap().present());
  // ...and the letter stays where the author put it.
  ASSERT_GE(stubLineWords[0].size(), 2u);
  EXPECT_EQ(stubLineWords[0][0], "Le");
  EXPECT_EQ(stubLineWords[0][1], "S");
}

// The sub-2x gate is the same one the pseudo-element path applies.
TEST_F(DropCapTest, IgnoresAMildlyEnlargedOpeningSpan) {
  makeParser(".let { font-size: 130%; }\n");
  parser->reader_.insideBody_ = true;
  openParagraph();
  feedSpan("let", "L");
  EXPECT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 0u);
}

TEST_F(DropCapTest, AChapterNumberOnItsOwnLineIsNoDropCap) {
  makeParser(".n { display: block; font-size: 300%; }");
  openParagraph();
  feedSpan("n", "1");
  EXPECT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 0);
}

TEST_F(DropCapTest, HeadingsAreNotJustified) {
  const auto alignment = [this](const std::string& css) {
    makeParser(css, CssTextAlign::Justify);
    const XML_Char* none[] = {nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "h1", none);
    const CssTextAlign heading = parser->currentTextBlock->getBlockStyle().alignment;
    ChapterHtmlReader::startElement(&parser->reader_, "span", none);
    EXPECT_EQ(parser->currentTextBlock->getBlockStyle().alignment, heading);
    return heading;
  };
  EXPECT_EQ(alignment("span { display: block; }"), CssTextAlign::Left);
  EXPECT_EQ(alignment("span { display: block; } h1 { text-align: justify; }"), CssTextAlign::Left);
  EXPECT_EQ(alignment("span { display: block; } h1 { text-align: center; }"), CssTextAlign::Center);
  makeParser("span { display: block; text-align: center; }", CssTextAlign::Justify);
  const XML_Char* none[] = {nullptr};
  ChapterHtmlReader::startElement(&parser->reader_, "h1", none);
  ChapterHtmlReader::startElement(&parser->reader_, "span", none);
  EXPECT_EQ(parser->currentTextBlock->getBlockStyle().alignment, CssTextAlign::Center);
}

// A single-size reader font (an SD-card font) has no 12/14/16/18pt ladder to snap to, so
// cssBlockFontId can only answer "no change" and an inline font-size is silently lost. A book
// that sets its small caps as `<small>` over literal capitals then renders them at FULL size,
// i.e. as plain capitals. Scaling the glyph bitmap is the only way to honour it.
TEST_F(DropCapTest, ScalesAnInlineFontSizeTheLadderCannotServe) {
  makeParser("small { font-size: 77%; }\n");
  parser->reader_.insideBody_ = true;
  openParagraph();
  feedWord("Le");

  const XML_Char* none[] = {nullptr};
  ChapterHtmlReader::startElement(&parser->reader_, "small", none);
  feedWord("ORSQUE");
  ChapterHtmlReader::endElement(&parser->reader_, "small");

  ASSERT_GE(parser->currentTextBlock->wordFonts.size(), 2u);
  EXPECT_EQ(parser->currentTextBlock->wordFonts[0], 0) << "an unsized word must carry no tag";
  // 77% snaps to the nearest eighth: 3/4, which decimates a 1-bit glyph on a clean period
  // instead of beating against the stem spacing.
  EXPECT_EQ(parser->currentTextBlock->wordFonts[1], -192);
  EXPECT_EQ(parser->currentTextBlock->effectiveWordScale(1), 192);
  EXPECT_EQ(parser->currentTextBlock->effectiveWordFont(1, 7), 7) << "a scale tag is not a font id";

  // The measured width has to follow the drawn size, or the next word lands inside this one.
  layout();
  ASSERT_FALSE(stubLineWords.empty());
  ASSERT_GE(stubLineWords[0].size(), 2u);
  ASSERT_GE(stubLineXPos[0].size(), 2u);
  const int leWidth = stubLineXPos[0][1] - stubLineXPos[0][0] - SPACE_WIDTH;
  EXPECT_EQ(leWidth, 2 * GLYPH_INK) << "the unscaled word keeps its full advance";
}

// A heading's own font-size on a single-size reader font: its words carry the scale tag, and the
// tag ends with the heading.
TEST_F(DropCapTest, ScalesABlockFontSizeTheLadderCannotServe) {
  makeParser("h2 { font-size: 1.5em; }\n");
  parser->reader_.insideBody_ = true;
  const XML_Char* none[] = {nullptr};
  ChapterHtmlReader::startElement(&parser->reader_, "h2", none);
  feedWord("Title");
  ASSERT_EQ(parser->currentTextBlock->wordFonts.size(), 1u);
  EXPECT_EQ(parser->currentTextBlock->wordFonts[0], -384);
  ChapterHtmlReader::endElement(&parser->reader_, "h2");

  openParagraph();
  feedWord("Body");
  const auto& bodyFonts = parser->currentTextBlock->wordFonts;
  EXPECT_TRUE(bodyFonts.empty() || bodyFonts[0] == 0) << "the heading's scale must not leak past it";
}

// Embedded Style off with Publisher Font on: the rules are loaded for the font, nothing else applies.
TEST_F(DropCapTest, EmbeddedStyleOffKeepsOnlyTheFontFamily) {
  const uint16_t key = fontFamilyKeyOf("Body");
  const int fontId = 4242;
  bookfonts::setFamilies(&key, &fontId, 1);
  const std::string css =
      "p { font-family: Body; margin-left: 40px; text-align: right; } p::first-letter { font-size: 300%; }";

  makeParser(css, CssTextAlign::Left, /*embeddedStyle=*/false);
  openParagraph();
  const BlockStyle& plain = parser->currentTextBlock->getBlockStyle();
  EXPECT_EQ(plain.fontId, fontId);
  EXPECT_EQ(plain.marginLeft, 0);
  EXPECT_EQ(plain.alignment, CssTextAlign::Left);
  feedParagraph(20);
  layout();
  ASSERT_FALSE(lines.empty());
  EXPECT_EQ(stubLineWords.front().front(), "Le");
  bookfonts::clear();
}

TEST_F(DropCapTest, TheLetterLeavesTheTextFlow) {
  makeParser("p::first-letter { font-size: 300%; }\n");
  openParagraph();
  feedParagraph(20);
  layout();

  ASSERT_FALSE(stubLineWords.empty());
  ASSERT_FALSE(stubLineWords[0].empty());
  // "Le" opened the paragraph; the L became the drop cap, so the flow starts at "e".
  EXPECT_EQ(stubLineWords[0][0], "e");
}

// The letter of "The" belongs to the first word left in the text; "A" is a word of its own.
TEST_F(DropCapTest, KnowsWhetherTheLetterStartsTheFirstWord) {
  struct Case {
    const char* css;
    const char* span;  // text of an enlarged span that opens the paragraph
    const char* text;
    const char* firstWord;
    bool opensWord;
    TextBlock::SourceRange range;
  };
  const Case cases[] = {
      {"p::first-letter { font-size: 300%; }\n", nullptr, "The cat ", "he", true, {0, 3}},
      {"p::first-letter { font-size: 300%; }\n", nullptr, "A man ", "man", false, {2, 5}},
      {".let { font-size: 300%; }\n", "T", "he cat ", "he", true, {1, 3}},
      {".let { font-size: 300%; }\n", "A", " man ", "man", false, {2, 5}},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.text);
    lines.clear();
    makeParser(c.css);
    parser->reader_.insideBody_ = true;
    openParagraph();
    if (c.span) feedSpan("let", c.span);
    ChapterHtmlReader::characterData(&parser->reader_, c.text, static_cast<int>(strlen(c.text)));
    layout();
    ASSERT_FALSE(lines.empty());
    const TextBlock& line = *lines[0];
    ASSERT_TRUE(line.getDropCap().present());
    ASSERT_STREQ(line.wordText(0), c.firstWord);
    EXPECT_EQ(line.dropCapOpensWord(0), c.opensWord);
    EXPECT_FALSE(line.dropCapOpensWord(1));
    EXPECT_EQ(line.wordSourceRange(0).start, c.range.start);
    EXPECT_EQ(line.wordSourceRange(0).end, c.range.end);
  }
}

// A line of right-to-left text is stored from left to right: the word after the letter is the last one.
TEST_F(DropCapTest, FindsTheWordAfterAHebrewLetter) {
  makeParser("p::first-letter { font-size: 300%; }\n");
  parser->reader_.insideBody_ = true;
  const XML_Char* rtl[] = {"dir", "rtl", nullptr};
  ChapterHtmlReader::startElement(&parser->reader_, "p", rtl);
  const char* text = "\u05E9\u05DC\u05D5\u05DD \u05DC\u05DA ";  // שלום לך
  ChapterHtmlReader::characterData(&parser->reader_, text, static_cast<int>(strlen(text)));
  layout();
  ASSERT_FALSE(lines.empty());
  const TextBlock& line = *lines[0];
  ASSERT_TRUE(line.getDropCap().present());
  const int first = line.firstWordInText([](const char* word) { return *word > ' ' || *word < 0; });
  ASSERT_EQ(first, line.wordCount() - 1);
  EXPECT_STREQ(line.wordText(static_cast<uint16_t>(first)), "\u05DC\u05D5\u05DD");
  EXPECT_TRUE(line.dropCapOpensWord(static_cast<uint16_t>(first)));
  EXPECT_EQ(line.dropCapTextBefore(static_cast<uint16_t>(first)), "\u05E9");
}

TEST_F(DropCapTest, KeepsTheFaceOfTheWordTheLetterCameFrom) {
  // An italic chapter opening must not get a regular initial: the glyph is measured and drawn
  // with the first word's own face, or the reserved column does not match what lands in it.
  makeParser("p::first-letter { font-size: 300%; }\n");
  openParagraph();
  parser->currentTextBlock->addWord("Le", EpdFontFamily::BOLD_ITALIC);
  for (int i = 0; i < 20; ++i) parser->currentTextBlock->addWord("syndicat", EpdFontFamily::BOLD_ITALIC);
  layout();

  ASSERT_FALSE(lines.empty());
  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.style, static_cast<uint8_t>(EpdFontFamily::BOLD_ITALIC));
}

TEST_F(DropCapTest, DropsDecorationAndScriptBitsFromTheDropCapFace) {
  // An underlined or superscripted opening word must not carry that into a letter drawn three
  // lines tall and outside the text flow -- only the face bits survive.
  makeParser("p::first-letter { font-size: 300%; }\n");
  openParagraph();
  const auto decorated =
      static_cast<EpdFontFamily::Style>(EpdFontFamily::BOLD | EpdFontFamily::UNDERLINE | EpdFontFamily::SUP);
  parser->currentTextBlock->addWord("Le", decorated);
  for (int i = 0; i < 20; ++i) parser->currentTextBlock->addWord("syndicat", decorated);
  layout();

  ASSERT_FALSE(lines.empty());
  const auto& cap = lines[0]->getDropCap();
  ASSERT_TRUE(cap.present());
  EXPECT_EQ(cap.style, static_cast<uint8_t>(EpdFontFamily::BOLD));
}

// The reserved column is an obstruction, not a text-indent: every alignment has to clear it.
// extractLine's right/center paths derive x from effectivePageWidth, which is already reduced by
// the indent, so without adding it back the line slides left into the drop cap.
TEST_F(DropCapTest, RightAndCentreAlignedLinesStayClearOfTheColumn) {
  for (const auto alignment : {CssTextAlign::Right, CssTextAlign::Center}) {
    lines.clear();
    makeParser("p::first-letter { font-size: 300%; }\n", alignment);
    openParagraph();
    feedParagraph(60);
    layout();

    ASSERT_FALSE(lines.empty());
    const auto& cap = lines[0]->getDropCap();
    ASSERT_TRUE(cap.present());
    const int expectedIndent = GLYPH_INK * cap.scale + SPACE_WIDTH;
    ASSERT_GE(stubLineXPos.size(), 3u);
    for (size_t i = 0; i < 3; ++i) {
      ASSERT_FALSE(stubLineXPos[i].empty());
      EXPECT_GE(stubLineXPos[i][0], expectedIndent)
          << "alignment " << static_cast<int>(alignment) << ", line " << i << " overlaps the drop cap";
    }
  }
}

// `::first-letter` is applied across whole classes of paragraph, so the guard has to hold for the
// quote marks EPUBs actually open dialogue with -- not just the ASCII one.
TEST_F(DropCapTest, LeavesAParagraphOpeningWithANonAsciiQuoteAlone) {
  for (const char* opening : {"\xE2\x80\x9CLe", "\xC2\xABLe"}) {  // U+201C left double quote, U+00AB «
    lines.clear();
    makeParser("p::first-letter { font-size: 300%; }\n");
    openParagraph();
    feedWord(opening);
    for (int i = 0; i < 20; ++i) feedWord("syndicat");
    layout();

    ASSERT_FALSE(lines.empty());
    EXPECT_FALSE(lines[0]->getDropCap().present()) << "opening " << opening << " became a drop cap";
  }
}

TEST_F(DropCapTest, IgnoresARuleThatOnlyMildlyEnlargesTheLetter) {
  // Under 2x there is no room beside the letter to wrap into, so the paragraph stays ordinary
  // and the letter keeps its place in the text.
  makeParser("p::first-letter { font-size: 130%; }\n");
  openParagraph();
  ASSERT_EQ(parser->currentTextBlock->getBlockStyle().dropCapLines, 0u);

  feedParagraph(20);
  layout();
  ASSERT_FALSE(lines.empty());
  EXPECT_FALSE(lines[0]->getDropCap().present());
  ASSERT_FALSE(stubLineWords.empty());
  ASSERT_FALSE(stubLineWords[0].empty());
  EXPECT_EQ(stubLineWords[0][0], "Le");
}

TEST_F(DropCapTest, LeavesAParagraphOpeningWithPunctuationAlone) {
  // `::first-letter` is applied by class across whole books; a paragraph that happens to open
  // with a quote must not blow that mark up to three lines tall.
  makeParser("p::first-letter { font-size: 300%; }\n");
  openParagraph();
  feedWord("\"Le");
  for (int i = 0; i < 20; ++i) feedWord("syndicat");
  layout();

  ASSERT_FALSE(lines.empty());
  EXPECT_FALSE(lines[0]->getDropCap().present());
  ASSERT_FALSE(stubLineXPos.empty());
  ASSERT_FALSE(stubLineXPos[0].empty());
  // No column was reserved, so the line keeps the paragraph's ordinary first-line indent: the
  // default paragraphIndentSpaces, two spaces.
  EXPECT_EQ(stubLineXPos[0][0], SPACE_WIDTH * 2);
}

TEST_F(ChapterHtmlSlimParserTest, ParagraphWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "p", attributes);
  ChapterHtmlReader::characterData(&parser.reader_, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, HeaderWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "h1", attributes);
  ChapterHtmlReader::characterData(&parser.reader_, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, HeadingBlocksAreNotHyphenated) {
  const XML_Char* noAttributes[] = {nullptr};
  parser.hyphenationEnabled = true;

  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "h2", noAttributes);
  ChapterHtmlReader::characterData(&parser.reader_, "Title ", 6);
  ASSERT_NE(parser.currentTextBlock, nullptr);
  EXPECT_FALSE(parser.currentTextBlock->isHyphenationEnabled());
  // A line break inside the heading starts another block of the same heading.
  ChapterHtmlReader::startElement(&parser.reader_, "br", noAttributes);
  ChapterHtmlReader::endElement(&parser.reader_, "br");
  ChapterHtmlReader::characterData(&parser.reader_, "More ", 5);
  EXPECT_FALSE(parser.currentTextBlock->isHyphenationEnabled());
  ChapterHtmlReader::endElement(&parser.reader_, "h2");

  ChapterHtmlReader::startElement(&parser.reader_, "p", noAttributes);
  ChapterHtmlReader::characterData(&parser.reader_, "Body ", 5);
  ASSERT_NE(parser.currentTextBlock, nullptr);
  EXPECT_TRUE(parser.currentTextBlock->isHyphenationEnabled());
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  parser.abortParse();
}

TEST_F(ChapterHtmlSlimParserTest, SpanWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "Before ", 7);
  ChapterHtmlReader::startElement(&parser.reader_, "span", attributes);
  ChapterHtmlReader::characterData(&parser.reader_, "[HIDDEN]", 8);
  ChapterHtmlReader::endElement(&parser.reader_, "span");
  ChapterHtmlReader::characterData(&parser.reader_, " After ", 7);

  ASSERT_EQ(parser.currentTextBlock->size(), 2);
  ASSERT_EQ(parser.currentTextBlock->wordAt(0), "Before");
  ASSERT_EQ(parser.currentTextBlock->wordAt(1), "After");
}

TEST_F(ChapterHtmlSlimParserTest, DivWithHiddenAttributeContentShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "div", attributes);
  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

// visibleTextOffset is the reading position KOReader sync resolves against, so it must count
// only text that actually reaches the layout. Hidden content is skipped by the renderer; if it
// still advanced the counter, every page after a hidden block would resolve to a later page than
// the text the reader can see.
TEST_F(ChapterHtmlSlimParserTest, HiddenTextDoesNotAdvanceTheVisibleOffset) {
  const XML_Char* hidden[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  parser.reader_.insideBody_ = true;

  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "abc", 3);
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  const uint32_t afterVisible = parser.reader_.textOffset();
  ASSERT_EQ(afterVisible, 3u) << "visible text must be counted";

  ChapterHtmlReader::startElement(&parser.reader_, "p", hidden);
  ChapterHtmlReader::characterData(&parser.reader_, "[HIDDEN]", 8);
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  EXPECT_EQ(parser.reader_.textOffset(), afterVisible) << "hidden text must not advance the offset";

  // ...and the counter resumes from the visible total, not from a position inflated by the
  // hidden run, so the next page's recorded offset still points at rendered text.
  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "de", 2);
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  EXPECT_EQ(parser.reader_.textOffset(), afterVisible + 2);
}

TEST_F(ChapterHtmlSlimParserTest, HiddenSubtreeContentDoesNotAdvanceTheVisibleOffset) {
  const XML_Char* hidden[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  parser.reader_.insideBody_ = true;

  // Nested inside the hidden element: the skip covers the whole subtree, not just its own text.
  ChapterHtmlReader::startElement(&parser.reader_, "div", hidden);
  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "buried", 6);
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  ChapterHtmlReader::endElement(&parser.reader_, "div");

  EXPECT_EQ(parser.reader_.textOffset(), 0u);
}

// HTML attribute names are case-insensitive, and real books do write HIDDEN.
TEST_F(ChapterHtmlSlimParserTest, UppercaseHiddenAttributeIsAlsoSkipped) {
  const XML_Char* attributes[] = {"HIDDEN", "HIDDEN", nullptr};

  parser.beginParse();
  parser.reader_.insideBody_ = true;
  ChapterHtmlReader::startElement(&parser.reader_, "p", attributes);
  ChapterHtmlReader::characterData(&parser.reader_, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
  EXPECT_EQ(parser.reader_.textOffset(), 0u);
}

// The status bar's character count leaves out furigana and whitespace, while the reading
// position still counts both.
TEST_F(ChapterHtmlSlimParserTest, ReadableCountSkipsFuriganaAndWhitespace) {
  parser.beginParse();
  parser.reader_.insideBody_ = true;

  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "a b\n", 4);
  ChapterHtmlReader::startElement(&parser.reader_, "ruby", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "\xE6\xBC\xA2\xE5\xAD\x97", 6);  // 漢字
  ChapterHtmlReader::startElement(&parser.reader_, "rt", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "\xE3\x81\x8B\xE3\x82\x93\xE3\x81\x98", 9);  // かんじ
  ChapterHtmlReader::endElement(&parser.reader_, "rt");
  ChapterHtmlReader::endElement(&parser.reader_, "ruby");
  ChapterHtmlReader::characterData(&parser.reader_,
                                   "\xE3\x80\x80"
                                   "c",
                                   4);  // ideographic space, c
  ChapterHtmlReader::endElement(&parser.reader_, "p");

  EXPECT_EQ(parser.getVisibleTextChars(), 11u);
  EXPECT_EQ(parser.getReadableTextChars(), 5u);  // a, b, 漢, 字, c
}

TEST_F(ChapterHtmlSlimParserTest, PassesIndentSettingsToNewTextBlock) {
  for (bool extraSpacing : {false, true}) {
    parser.extraParagraphSpacing = extraSpacing;
    parser.currentTextBlock.reset();
    parser.setParagraphIndentSpaces(5);
    parser.startNewTextBlock(BlockStyle());
    ASSERT_NE(parser.currentTextBlock, nullptr);
    EXPECT_EQ(parser.currentTextBlock->paragraphIndentSpaces, 5);
  }
}

}  // namespace

// The x position of the first word of the line just emitted.
static int16_t firstWordX(const TextBlock& line) { return line.wordXpos(0); }

TEST(ParagraphIndentation, OverridesNonnegativeCssAndPreservesHangingIndent) {
  GfxRenderer renderer;
  for (int cssIndent : {-6, 0, 13}) {
    for (uint8_t spaces : {0, 1, 2, 5}) {
      BlockStyle style;
      style.alignment = CssTextAlign::Left;
      style.textIndentDefined = true;
      style.textIndent = cssIndent;
      ParsedText text(false, false, style, spaces);
      text.addWord("word", EpdFontFamily::REGULAR);
      bool sawLine = false;
      text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
        sawLine = true;
        EXPECT_EQ(firstWordX(*line), cssIndent < 0 ? cssIndent : 4 * spaces);
      });
      EXPECT_TRUE(sawLine);
    }
  }
  for (uint8_t spaces : {0, 2}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    ParsedText text(false, false, style, spaces);
    text.addWord("word", EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(
        renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(firstWordX(*line), 4 * spaces); });
  }
}

TEST(ParagraphIndentation, PreservesAlignmentEligibilityAndScaledSpaceRounding) {
  GfxRenderer renderer;
  for (const auto alignment : {CssTextAlign::Left, CssTextAlign::Center}) {
    for (uint8_t spaces : {0, 2}) {
      BlockStyle style;
      style.alignment = alignment;
      style.textIndentDefined = true;
      style.textIndent = 0;
      ParsedText text(false, false, style, spaces);
      text.addWord("word", EpdFontFamily::REGULAR);
      text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
        if (alignment == CssTextAlign::Left)
          EXPECT_EQ(firstWordX(*line), 4 * spaces);
        else
          EXPECT_EQ(firstWordX(*line), 84);
      });
    }
  }
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  ParsedText text(false, false, style, 2);
  text.addWord("word", EpdFontFamily::REGULAR);
  text.layoutAndExtractLines(
      renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(firstWordX(*line), 6); }, true,
      /*lineCompression=*/1.0f, /*characterSpacing=*/0, /*wordSpacingPercent=*/75);
}

TEST(ParagraphIndentation, BookUsesTheBooksTextIndent) {
  GfxRenderer renderer;
  const auto firstX = [&](const BlockStyle& style, const uint8_t setting) {
    ParsedText text(false, false, style, setting);
    text.addWord("word", EpdFontFamily::REGULAR);
    int x = -1;
    text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
      if (x < 0) x = firstWordX(*line);
    });
    return x;
  };
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  // No text-indent in the book: none, or the fallback spaces when paragraphs have no extra spacing.
  EXPECT_EQ(firstX(style, paragraph_indent::BOOK), 0);
  EXPECT_EQ(firstX(style, paragraph_indent::BOOK_OR_SPACES), 4 * paragraph_indent::BOOK_FALLBACK_SPACES);
  // The book's own value, including 0 (the first paragraph after a heading).
  style.textIndentDefined = true;
  style.textIndent = 0;
  EXPECT_EQ(firstX(style, paragraph_indent::BOOK_OR_SPACES), 0);
  style.textIndent = 15;
  EXPECT_EQ(firstX(style, paragraph_indent::BOOK), 15);
  // A fixed setting ignores it.
  EXPECT_EQ(firstX(style, 2), 8);
}

TEST(ParagraphIndentation, ReducesOnlyFirstLineAvailableWidth) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  for (uint8_t spaces : {1, 2, 5}) {
    ParsedText text(false, false, style, spaces);
    text.addWord("ab", EpdFontFamily::REGULAR);
    text.addWord("cd", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 40, [&](std::unique_ptr<TextBlock>, auto) { ++lines; });
    EXPECT_EQ(lines, spaces == 1 ? 1u : 2u);
  }
}

TEST(ParagraphIndentation, PreviewKeyTracksOffAndWidths) {
  textsettings::PreviewKey off;
  EXPECT_EQ(off.paragraphIndentSpaces, 2);
  off.paragraphIndentSpaces = 0;
  auto on = off;
  on.paragraphIndentSpaces = 5;
  EXPECT_NE(off, on);
  on.paragraphIndentSpaces = 2;
  EXPECT_NE(off, on);
}

TEST(ParagraphIndentation, MigratesLegacySettingsAndClampsWidths) {
  EXPECT_EQ(migrateParagraphIndentSpaces(false, 0, true), paragraph_indent::BOOK);
  EXPECT_EQ(migrateParagraphIndentSpaces(false, 0, false), paragraph_indent::BOOK);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, paragraph_indent::BOOK, false), paragraph_indent::BOOK);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 0, false), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 2, true), 2);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 5, false), 5);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, -1, false), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 300, false), 5);
}

TEST(TextSpacingLayout, TrackingSeparatesCjkTokensAndScalesWordSpaces) {
  GfxRenderer renderer;
  for (bool hyphenation : {false, true}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    text.addWord("一二三", EpdFontFamily::REGULAR);
    text.addWord("四五", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    std::vector<int16_t> xpos;
    text.layoutAndExtractLines(
        renderer, 0, 200,
        [&](std::unique_ptr<TextBlock> block, auto) {
          ++lines;
          for (uint16_t i = 0; i < block->wordCount(); ++i) xpos.push_back(block->wordXpos(i));
        },
        true, 1.0f, -1, 150);
    EXPECT_EQ(lines, 1u);
    // 8 px glyph with -1 px tracking, also before the 4 px space scaled to 150% between the two tokens.
    EXPECT_EQ(xpos, (std::vector<int16_t>{0, 7, 14, 27, 34}));
  }
  EXPECT_EQ(renderer.getTextAdvanceX(0, "ab", EpdFontFamily::REGULAR), 16);
  EXPECT_EQ(renderer.getSpaceWidth(0, EpdFontFamily::REGULAR), 4);
}

// "ab" made of two tokens, as in a<b>b</b>: the line's width counts the spacing after every letter, the last one's too.
TEST(TextSpacingLayout, TrackedLinesEndAtTheRightEdge) {
  GfxRenderer renderer;
  constexpr int width = 100;
  for (const CssTextAlign alignment : {CssTextAlign::Right, CssTextAlign::Justify}) {
    for (const int8_t tracking : {-2, 0, 3}) {
      BlockStyle style;
      style.alignment = alignment;
      ParsedText text(false, false, style, 0);
      for (int i = 0; i < 12; ++i) {
        text.addWord("a", EpdFontFamily::REGULAR);
        text.addWord("b", EpdFontFamily::BOLD, false, true);
      }
      std::vector<int> ends;
      text.layoutAndExtractLines(
          renderer, 0, width,
          [&](std::unique_ptr<TextBlock> line, auto) {
            const uint16_t last = line->wordCount() - 1;
            ends.push_back(line->wordXpos(last) +
                           renderer.getTextAdvanceX(0, line->wordText(last), line->wordStyle(last), tracking));
          },
          true, 1.0f, tracking, 100);
      ASSERT_GT(ends.size(), 1u);
      if (alignment == CssTextAlign::Justify) ends.pop_back();  // the last line is not stretched
      for (const int end : ends) {
        EXPECT_LE(end, width) << "tracking " << int{tracking};
        EXPECT_GE(end, alignment == CssTextAlign::Right ? width : width - 4) << "tracking " << int{tracking};
      }
    }
  }
}

TEST(TextSpacingLayout, NoBreakSpacesLeaveNoBlankLine) {
  GfxRenderer renderer;
  for (const bool hyphenation : {false, true}) {
    for (int width = 48; width <= 240; ++width) {
      SCOPED_TRACE("width " + std::to_string(width) + (hyphenation ? " hyphenated" : ""));
      BlockStyle style;
      style.alignment = CssTextAlign::Justify;
      ParsedText text(hyphenation, false, style, 0);
      const auto addGroup = [&text](std::initializer_list<const char*> words) {
        for (const char* word : words) {
          if (word != *words.begin()) text.addWord(" ", EpdFontFamily::REGULAR, false, true);
          text.addWord(word, EpdFontFamily::REGULAR, false, word != *words.begin());
        }
      };
      addGroup({"Then"});
      addGroup({"Mr.", "Smith"});
      addGroup({"and"});
      addGroup({"one", "two", "three", "four", "five", "six", "seven", "eight"});
      std::string lines;
      text.layoutAndExtractLines(renderer, 0, static_cast<uint16_t>(width), [&](std::unique_ptr<TextBlock> line, auto) {
        std::string words;
        for (uint16_t i = 0; i < line->wordCount(); ++i) words += line->wordText(i);
        EXPECT_NE(words.find_first_not_of(' '), std::string::npos) << "blank line after " << lines;
        EXPECT_EQ(words.find_first_not_of(' '), 0u);
        const uint16_t last = line->wordCount() - 1;
        EXPECT_LE(line->wordXpos(last) + renderer.getTextAdvanceX(0, line->wordText(last), line->wordStyle(last)),
                  width);
        lines += words + "|";
      });
      // 8 px a letter and 4 px a space: a group that fits a line stays whole.
      if (width >= 68) EXPECT_NE(lines.find("Mr. Smith"), std::string::npos) << lines;
      if (width < 68) EXPECT_NE(lines.find("Mr.|Smith"), std::string::npos) << lines;
      // A wider one fills its lines.
      if (width >= 100 && width < 120) EXPECT_NE(lines.find("|one two three|"), std::string::npos) << lines;
    }
  }
}

TEST(TextSpacingLayout, AttachedPartsWiderThanALineFillIt) {
  GfxRenderer renderer;
  for (const bool hyphenation : {false, true}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    // 8 px a letter: five parts of 16 px fit a line.
    for (int part = 0; part < 12; ++part) text.addWord("ab", EpdFontFamily::REGULAR, false, part > 0);
    stubLineWords.clear();
    text.layoutAndExtractLines(renderer, 0, 80, [](std::unique_ptr<TextBlock> line, auto) { captureLine(*line); });
    ASSERT_EQ(stubLineWords.size(), 3u);
    EXPECT_EQ(stubLineWords[0].size(), 5u);
    EXPECT_EQ(stubLineWords[1].size(), 5u);
    EXPECT_EQ(stubLineWords[2].size(), 2u);
  }
}

TEST(TextSpacingLayout, WordSpacingChangesWrapThreshold) {
  GfxRenderer renderer;
  for (uint8_t percent : {50, 100, 125, 200}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, false, style, 0);
    text.addWord("ab", EpdFontFamily::REGULAR);
    text.addWord("cd", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(
        renderer, 0, 36, [&](std::unique_ptr<TextBlock>, auto) { ++lines; }, true, 1.0f, 0, percent);
    EXPECT_EQ(lines, percent > 100 ? 2u : 1u);  // 16 + 16 + scaled 4 px space
  }
}

TEST(TextSpacingLayout, CachedPageRestoresSpacing) {
  // Character spacing is a reader-wide setting here (part of the ReaderRenderSpec the section
  // header validates), not a per-block property: TextBlock serializes the CSS letter-spacing only.
  GTEST_SKIP() << "this fork keeps character spacing in the section header, not in each block";

  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  style.textIndentDefined = true;
  ParsedText text(false, false, style);
  text.addWord("一二三", EpdFontFamily::REGULAR);
  text.addWord("四五", EpdFontFamily::REGULAR);
  const auto path = (testDir() / "crosspoint-text-spacing.bin").string();
  unsigned lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 200,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        Page page;
        page.elements.push_back(std::make_unique<PageLine>(std::move(line), 4, 12));
        const auto* original = static_cast<const PageLine&>(*page.elements[0]).getBlock();
        {
          HalFile file;
          ASSERT_TRUE(file.open(path.c_str(), "wb"));
          ASSERT_TRUE(page.serialize(file));
        }
        HalFile file;
        ASSERT_TRUE(file.open(path.c_str(), "rb"));
        auto cachedPage = Page::deserialize(file);
        ASSERT_NE(cachedPage, nullptr);
        ASSERT_EQ(cachedPage->elements.size(), 1);
        const auto* cached = static_cast<const PageLine&>(*cachedPage->elements[0]).getBlock();
        ASSERT_NE(cached, nullptr);
        EXPECT_EQ(cached->getBlockStyle().characterSpacing, -2);
        ASSERT_EQ(cached->wordCount(), 5);
        EXPECT_EQ(cached->wordXpos(3) - cached->wordXpos(2), 10);  // 8 + half-width space
        EXPECT_EQ(file.position(), file.size());
        ASSERT_EQ(cached->wordCount(), original->wordCount());
        for (uint16_t i = 0; i < original->wordCount(); ++i) EXPECT_EQ(cached->wordXpos(i), original->wordXpos(i));
      },
      true, 1.0f, -2, 50);
  EXPECT_EQ(lines, 1u);
  std::filesystem::remove(path);
}

TEST_F(ChapterHtmlSlimParserTest, ParserAppliesTextSpacingToParagraphs) {
  parser.setTextSpacing(-1, 150);
  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  const std::string text = "\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89 \xe5\x9b\x9b\xe4\xba\x94";  // 一二三 四五
  ChapterHtmlReader::characterData(&parser.reader_, text.c_str(), static_cast<int>(text.size()));
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  parser.makePages();
  ASSERT_NE(parser.currentPage, nullptr);
  unsigned lines = 0;
  std::vector<int16_t> xpos;
  for (const auto& element : parser.currentPage->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    ++lines;
    EXPECT_EQ(block.getBlockStyle().characterSpacing, -1);
    for (uint16_t i = 0; i < block.wordCount(); ++i) xpos.push_back(block.wordXpos(i));
  }
  EXPECT_EQ(lines, 1u);
  ASSERT_EQ(xpos.size(), 5u);
  EXPECT_EQ(xpos[1] - xpos[0], 7);   // 8 px glyph, -1 px tracking
  EXPECT_EQ(xpos[3] - xpos[2], 13);  // the same plus 150% of a 4 px space
}

TEST_F(ChapterHtmlSlimParserTest, NfdWordAcrossInlineStyleKeepsSourceRange) {
  parser.beginParse();
  ChapterHtmlReader::startElement(&parser.reader_, "body", nullptr);
  ChapterHtmlReader::startElement(&parser.reader_, "p", nullptr);
  const std::string prefix = "Cafe\xCC\x81";
  ChapterHtmlReader::characterData(&parser.reader_, prefix.c_str(), static_cast<int>(prefix.size()));
  ChapterHtmlReader::startElement(&parser.reader_, "b", nullptr);
  ChapterHtmlReader::characterData(&parser.reader_, "s", 1);
  ChapterHtmlReader::endElement(&parser.reader_, "b");
  ChapterHtmlReader::endElement(&parser.reader_, "p");
  parser.makePages();
  ASSERT_NE(parser.currentPage, nullptr);
  std::string selected;
  uint32_t previousEnd = 0;
  unsigned words = 0;
  for (const auto& element : parser.currentPage->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    for (uint16_t i = 0; i < block.wordCount(); ++i) {
      const auto range = block.wordSourceRange(i);
      EXPECT_EQ(range.start, words == 0 ? 0u : 5u);
      EXPECT_EQ(range.end, words == 0 ? 5u : 6u);
      ASSERT_TRUE(clippingText::append(selected, block.wordText(i), range.start > previousEnd ? ' ' : '\0', 4096,
                                       block.wordHasDiscretionaryHyphen(i)));
      previousEnd = range.end;
      ++words;
    }
  }
  EXPECT_EQ(words, 2u);
  EXPECT_EQ(selected, "Caf\xC3\xA9s");
}

class ClippingParagraphTest : public ChapterHtmlSlimParserTest {};

TEST_P(ClippingParagraphTest, CachedBlocksSeparateAdjacentParagraphs) {
  EXPECT_EQ(parseToParagraphText(GetParam()), "one\ntwo");
}

TEST_F(ChapterHtmlSlimParserTest, TextBetweenBlocksStaysInItsOwnParagraph) {
  EXPECT_EQ(parseToParagraphText("<p>one</p>two<div>three</div>"), "one\ntwo\nthree");
}

INSTANTIATE_TEST_SUITE_P(ClippingBoundaries, ClippingParagraphTest,
                         ::testing::Values("<p>one</p><p>two</p>", "<p>one</p>\n  <p>two</p>",
                                           "<div>one</div><div>two</div>", "<div>one</div>\n  <div>two</div>",
                                           "<p>one<br/>two</p>", "<p>o<b>ne</b></p><p>two</p>",
                                           "<p>one</p><p>&#160;two</p>", "<p>one</p><p>&#8239;two</p>",
                                           "one<div>two</div>", "<div>one<div>two</div></div>",
                                           "<div>one<p>two</p></div>", "<div>one<h3>two</h3></div>"));

TEST(TextSpacingLayout, ParagraphMarkerSurvivesBidiAndOnlyMarksFirstExtractedLine) {
  GfxRenderer renderer;
  for (const bool focus : {false, true}) {
    BlockStyle style;
    style.isRtl = true;
    style.directionDefined = true;
    style.alignment = CssTextAlign::Right;
    ParsedText text(false, focus, style, 0);
    text.addWord("אחד", EpdFontFamily::REGULAR);
    text.addWord("alpha", EpdFontFamily::REGULAR);
    text.addWord("beta", EpdFontFamily::REGULAR);
    text.addWord("שני", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    unsigned starts = 0;
    auto inspect = [&](std::unique_ptr<TextBlock> block, auto) {
      for (uint16_t i = 0; i < block->wordCount(); ++i) {
        if (!block->wordStartsParagraph(i)) continue;
        EXPECT_EQ(lines, 0u);
        EXPECT_STREQ(block->wordText(i), "אחד");
        ++starts;
      }
      ++lines;
    };
    text.layoutAndExtractLines(renderer, 0, 100, inspect, false);
    ASSERT_GT(lines, 0u);
    ASSERT_GT(text.size(), 0u);
    text.layoutAndExtractLines(renderer, 0, 100, inspect);
    EXPECT_EQ(starts, 1u);
    EXPECT_GT(lines, 1u);
  }
}

// Lays out justified words (text, attached to the word before) into stubLineWords and stubLineXPos.
void layOutJustified(const bool rtl, const uint16_t width, std::initializer_list<std::pair<const char*, bool>> words) {
  GfxRenderer renderer;
  BlockStyle style;
  style.isRtl = rtl;
  style.directionDefined = true;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, false, style, 0);
  for (const auto& [word, attach] : words) text.addWord(word, EpdFontFamily::REGULAR, false, attach);
  stubLineWords.clear();
  stubLineXPos.clear();
  text.layoutAndExtractLines(renderer, 0, width, [](std::unique_ptr<TextBlock> block, auto) { captureLine(*block); });
}

TEST(TextSpacingLayout, TrailingNoBreakSpaceTakesNoJustificationInReorderedLine) {
  // Three 16 px words, two 4 px gaps and the 4 px space token leave 24 px for the two gaps.
  layOutJustified(false, 84, {{"אב", false}, {"גד", false}, {"ab", false}, {" ", true}, {"cdcdcd", false}});
  ASSERT_EQ(stubLineXPos.size(), 2u);
  EXPECT_EQ(stubLineWords[0], (std::vector<std::string>{"גד", "אב", "ab", " "}));
  EXPECT_EQ(stubLineXPos[0], (std::vector<int16_t>{0, 32, 64, 80}));
}

TEST(TextSpacingLayout, OnlyTheGapBeforeASpaceTokenIsStretched) {
  // The gap before the space token takes the spare 24 px; the token is attached to the next word.
  layOutJustified(false, 64, {{"ab", false}, {" ", false}, {"cd", true}, {"efefef", false}});
  ASSERT_EQ(stubLineXPos.size(), 2u);
  EXPECT_EQ(stubLineXPos[0], (std::vector<int16_t>{0, 44, 48}));

  // Too long for the bidi pass, so the words are placed from the right edge in logical order.
  std::string longWord;
  for (int i = 0; i < 130; ++i) longWord += "ג";
  layOutJustified(true, 1100, {{"אב", false}, {" ", false}, {longWord.c_str(), true}, {"הוהוהו", false}});
  ASSERT_EQ(stubLineXPos.size(), 2u);
  EXPECT_EQ(stubLineXPos[0], (std::vector<int16_t>{1084, 1040, 0}));
}

TEST(TextSpacingLayout, LineThatDoesNotFitATextBlockIsDroppedAndReported) {
  for (const bool focus : {false, true}) {
    GfxRenderer renderer;
    renderer.boldGlyphAdvance = 1;  // keeps more than 64 KB of text on one line
    ParsedText text(false, focus);
    text.addWord("hello", EpdFontFamily::REGULAR);
    std::string longWord;
    for (int i = 0; i < 1000; ++i) longWord += "ẁ";  // 3 bytes
    for (int i = 0; i < 22; ++i) text.addWord(longWord, EpdFontFamily::BOLD);
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 30000, [&](std::unique_ptr<TextBlock>, auto) { ++lines; });
    EXPECT_EQ(lines, 0u);
    EXPECT_TRUE(text.hadDroppedWords());
  }
}

TEST(KoreanLayout, HangulWordsStayWholeAndWrapAtSpaces) {
  GfxRenderer renderer;
  {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, false, style, 0);
    text.addWord("가나다", EpdFontFamily::REGULAR);
    text.addWord("라마", EpdFontFamily::REGULAR);
    text.addWord("3개를", EpdFontFamily::REGULAR);
    text.addWord("iPhone을", EpdFontFamily::REGULAR);
    stubLineWords.clear();
    text.layoutAndExtractLines(renderer, 0, 60, [](std::unique_ptr<TextBlock> block, auto) { captureLine(*block); });
    // 가나다 라마 is 24 + 4 + 16 px; adding 3개를 would need 72 px, and no break exists inside it.
    const std::vector<std::vector<std::string>> expected{{"가나다", "라마"}, {"3개를"}, {"iPhone을"}};
    EXPECT_EQ(stubLineWords, expected);
  }
}

TEST(KoreanLayout, JustifiedHangulStretchesOnlyWordSpaces) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, false, style, 0);
  for (const char* word : {"가나", "다라", "마바", "사아"}) text.addWord(word, EpdFontFamily::REGULAR);
  unsigned lines = 0;
  stubLineXPos.clear();
  text.layoutAndExtractLines(renderer, 0, 60, [&](std::unique_ptr<TextBlock> block, auto) {
    lines++;
    captureLine(*block);
  });
  EXPECT_EQ(lines, 2u);
  // 3 x 16 px words + 2 x 4 px spaces leave 4 px, split across the two spaces only.
  ASSERT_FALSE(stubLineXPos.empty());
  EXPECT_EQ(stubLineXPos[0], (std::vector<int16_t>{0, 22, 44}));
}

TEST(KoreanLayout, HangulGluedAcrossInlineStyleIsUnbreakable) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, false, style);
  text.addWord("가나", EpdFontFamily::REGULAR);
  text.addWord("한국", EpdFontFamily::REGULAR);
  text.addWord("어", EpdFontFamily::BOLD, false, /*attachToPrevious=*/true);
  stubLineWords.clear();
  text.layoutAndExtractLines(renderer, 0, 40, [](std::unique_ptr<TextBlock> block, auto) { captureLine(*block); });
  // 가나 한국 fits in 36 px, but 어 is glued to 한국, so the whole word moves down.
  const std::vector<std::vector<std::string>> expected{{"가나"}, {"한국", "어"}};
  EXPECT_EQ(stubLineWords, expected);
}

TEST(XhtmlDoctypeTest, FeedsADoctypeWhereTheChapterNamesNoDtd) {
  const auto patch = [](const char* text) { return xhtml::findDoctypePatch(text, std::strlen(text)); };

  // No DOCTYPE: fed right before the root element, after the XML declaration.
  auto p = patch("<?xml version=\"1.0\"?>\n<html><body>&nbsp;</body></html>");
  EXPECT_TRUE(p.inject);
  EXPECT_EQ(p.keep, 22u);
  EXPECT_EQ(p.skip, 0u);

  // UTF-16, with a BOM or without: an ASCII DOCTYPE would corrupt it, so it is left alone.
  const char utf16le[] = "\xFF\xFE<\0h\0t\0m\0l\0>\0";
  EXPECT_FALSE(xhtml::findDoctypePatch(utf16le, sizeof(utf16le) - 1).inject);
  const char utf16be[] = "\xFE\xFF\0<\0h\0t\0m\0l\0>";
  EXPECT_FALSE(xhtml::findDoctypePatch(utf16be, sizeof(utf16be) - 1).inject);
  const char utf16NoBom[] = "<\0h\0t\0m\0l\0>\0";
  EXPECT_FALSE(xhtml::findDoctypePatch(utf16NoBom, sizeof(utf16NoBom) - 1).inject);

  // HTML5's bare DOCTYPE is replaced.
  p = patch("<!DOCTYPE html><html/>");
  EXPECT_TRUE(p.inject);
  EXPECT_EQ(p.keep, 0u);
  EXPECT_EQ(p.skip, 15u);
  p = patch("<!-- c --><!doctype html>\n<html/>");
  EXPECT_TRUE(p.inject);
  EXPECT_EQ(p.keep, 10u);
  EXPECT_EQ(p.skip, 15u);

  // A DOCTYPE that names a DTD, or carries its own declarations, is the document's business.
  EXPECT_FALSE(patch("<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" \"x.dtd\"><html/>").inject);
  EXPECT_FALSE(patch("<!DOCTYPE html SYSTEM \"x.dtd\"><html/>").inject);
  EXPECT_FALSE(patch("<!DOCTYPE html [<!ENTITY nbsp \"&#160;\">]><html/>").inject);

  // A prolog that runs past the first read cannot be judged.
  EXPECT_FALSE(patch("<?xml version=\"1.0\"").inject);
  EXPECT_FALSE(patch("<!DOCTYPE html").inject);
  EXPECT_FALSE(patch("  \n").inject);
}

namespace {

// Drives the parser through its real element callbacks with a stylesheet and collects the words
// of every finished page, for layout behaviours that only show across page boundaries.
class ChapterPagingTest : public ::testing::Test {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{cssCacheDir()};
  std::unique_ptr<ChapterHtmlSlimParser> parser;
  std::vector<std::vector<std::string>> pages;
  std::vector<std::unique_ptr<Page>> pageObjects;

  std::string caseDir() const {
    const auto dir =
        testDir() / ("matcha-paging-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    std::filesystem::create_directories(dir);
    return dir.string();
  }

  void makeParser(const std::string& css, const uint16_t viewportHeight = 800) {
    if (!css.empty()) {
      const auto path = std::filesystem::path(caseDir()) / "paging.css";
      std::FILE* f = std::fopen(path.string().c_str(), "wb");
      ASSERT_NE(f, nullptr);
      std::fwrite(css.data(), 1, css.size(), f);
      std::fclose(f);
      HalFile file;
      ASSERT_TRUE(file.open(path.string().c_str(), "rb"));
      ASSERT_TRUE(cssParser.loadFromStream(file));
    }
    auto onPage = [this](std::unique_ptr<Page> page, uint16_t, uint16_t, uint32_t) {
      std::vector<std::string> words;
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& block = *static_cast<const PageLine&>(*element).getBlock();
        for (uint16_t i = 0; i < block.wordCount(); ++i) words.emplace_back(block.wordText(i));
      }
      pages.push_back(std::move(words));
      pageObjects.push_back(std::move(page));
    };
    parser = std::make_unique<ChapterHtmlSlimParser>(
        nullptr, filepath, renderer, 0, 1.0f, false, static_cast<uint8_t>(CssTextAlign::Left),
        static_cast<uint16_t>(renderer.getScreenWidth()), viewportHeight, false, false, false, onPage, true, "", "", 0,
        std::vector<std::string>{}, std::function<void()>{}, &cssParser);
    parser->currentTextBlock = std::make_unique<ParsedText>(false);
    parser->blockStyleStack.push_back(BlockStyle{});
    parser->reader_.insideBody_ = true;
  }

  void open(const char* tag, const char* classAttr = nullptr) {
    if (classAttr != nullptr) {
      const XML_Char* attributes[] = {"class", classAttr, nullptr};
      ChapterHtmlReader::startElement(&parser->reader_, tag, attributes);
    } else {
      const XML_Char* attributes[] = {nullptr};
      ChapterHtmlReader::startElement(&parser->reader_, tag, attributes);
    }
  }
  void text(const char* s) { ChapterHtmlReader::characterData(&parser->reader_, s, static_cast<int>(strlen(s))); }
  void close(const char* tag) { ChapterHtmlReader::endElement(&parser->reader_, tag); }
  void para(const char* s, const char* classAttr = nullptr) {
    open("p", classAttr);
    text(s);
    close("p");
  }
  void finish() { ASSERT_TRUE(parser->finishParse()); }

  // Index of the page holding `word`, or -1.
  int pageOf(const std::string& word) const {
    for (size_t p = 0; p < pages.size(); ++p) {
      if (std::find(pages[p].begin(), pages[p].end(), word) != pages[p].end()) return static_cast<int>(p);
    }
    return -1;
  }
};

TEST_F(ChapterPagingTest, BreakBeforeStartsNewPage) {
  makeParser(".chapter { page-break-before: always; }\n");
  para("one");
  para("two", "chapter");
  finish();
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pageOf("one"), 0);
  EXPECT_EQ(pageOf("two"), 1);
}

TEST_F(ChapterPagingTest, BreakAfterAppliesToFollowingContent) {
  makeParser(".end { break-after: page; }\n");
  para("one", "end");
  para("two");
  finish();
  EXPECT_EQ(pageOf("one"), 0);
  EXPECT_EQ(pageOf("two"), 1);
}

TEST_F(ChapterPagingTest, EmptyBlockDoesNotConsumePendingBreak) {
  makeParser(".chapter { page-break-before: always; }\n");
  para("one");
  open("div", "chapter");
  close("div");
  para("two");
  finish();
  EXPECT_EQ(pageOf("two"), 1);
}

TEST_F(ChapterPagingTest, TerminalBreakAfterDoesNotCreateEmptyPage) {
  makeParser(".end { page-break-after: always; }\n");
  para("one", "end");
  finish();
  EXPECT_EQ(pages.size(), 1u);
}

// Widow/orphan control. Each word is wider than half the 480 px viewport, so every word is one
// line; 19 px per line (the stub's 18 px ink plus the gap floor), so 5 lines fill 95 px.
class ChapterWidowOrphanTest : public ChapterPagingTest {
 protected:
  static constexpr uint16_t FIVE_LINES = 95;
  static std::string lineWord(const char tag, const int n) {
    std::string w(55, tag);
    w[0] = static_cast<char>('0' + n);
    return w;
  }
  void lines(const char* tag, const char tagChar, const int count) {
    open(tag);
    for (int n = 1; n <= count; ++n) {
      const std::string w = lineWord(tagChar, n) + " ";
      text(w.c_str());
    }
    close(tag);
  }
  int pageOfLine(const char tagChar, const int n) const { return pageOf(lineWord(tagChar, n)); }
};

TEST_F(ChapterWidowOrphanTest, LoneFirstLineMovesToNextPage) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 4);
  lines("p", 'b', 3);
  finish();
  EXPECT_EQ(pageOfLine('a', 4), 0);
  EXPECT_EQ(pageOfLine('b', 1), 1);
  EXPECT_EQ(pageOfLine('b', 2), 1);
}

TEST_F(ChapterWidowOrphanTest, LoneLastLineTakesALineAlong) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 2);
  lines("p", 'b', 4);
  finish();
  EXPECT_EQ(pageOfLine('b', 2), 0);
  EXPECT_EQ(pageOfLine('b', 3), 1);
  EXPECT_EQ(pageOfLine('b', 4), 1);
}

TEST_F(ChapterWidowOrphanTest, TwoLineParagraphMovesWhole) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 3);
  lines("p", 'b', 3);
  finish();
  EXPECT_EQ(pageOfLine('a', 3), 0);
  EXPECT_EQ(pageOfLine('b', 1), 1);
}

TEST_F(ChapterWidowOrphanTest, HeadingMovesWithTheParagraphAfterIt) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 4);
  lines("h2", 'h', 1);
  lines("p", 'b', 3);
  finish();
  EXPECT_EQ(pageOfLine('a', 4), 0);
  EXPECT_EQ(pageOfLine('h', 1), 1);
  EXPECT_EQ(pageOfLine('b', 1), 1);
}

TEST_F(ChapterWidowOrphanTest, HeadingStaysWhenFollowedOnItsPage) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 1);
  lines("h2", 'h', 1);
  lines("p", 'b', 6);
  finish();
  EXPECT_EQ(pageOfLine('h', 1), 0);
  EXPECT_EQ(pageOfLine('b', 3), 0);
  EXPECT_EQ(pageOfLine('b', 4), 1);
}

TEST_F(ChapterWidowOrphanTest, AnOrdinaryBreakIsUnchanged) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 8);
  finish();
  EXPECT_EQ(pageOfLine('a', 5), 0);
  EXPECT_EQ(pageOfLine('a', 6), 1);
}

// Words of every PageLine, one vector per line, across all pages.
class ChapterWhitespaceTest : public ChapterPagingTest {
 protected:
  std::vector<std::vector<std::string>> allLines() const {
    std::vector<std::vector<std::string>> out;
    for (const auto& page : pageObjects) {
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& block = *static_cast<const PageLine&>(*element).getBlock();
        std::vector<std::string> words;
        for (uint16_t i = 0; i < block.wordCount(); ++i) words.emplace_back(block.wordText(i));
        out.push_back(std::move(words));
      }
    }
    return out;
  }
};

TEST_F(ChapterWhitespaceTest, PreElementKeepsLinesAndIndentationWithoutLeaking) {
  makeParser("");
  open("pre");
  text("\nline one\n  two");
  close("pre");
  para("x   y");
  finish();
  const auto lines = allLines();
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[0], (std::vector<std::string>{"line", "one"}));
  EXPECT_EQ(lines[1], (std::vector<std::string>{" ", " ", "two"}));
  EXPECT_EQ(lines[2], (std::vector<std::string>{"x", "y"}));
}

TEST_F(ChapterWhitespaceTest, PreWrapKeepsSpaceRunsAcrossCallbacks) {
  makeParser(".code { white-space: pre-wrap; }\n");
  open("div", "code");
  text("a ");
  text("  b\n");
  text("c");
  close("div");
  finish();
  const auto lines = allLines();
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0], (std::vector<std::string>{"a", " ", " ", "b"}));
  EXPECT_EQ(lines[1], (std::vector<std::string>{"c"}));
}

// pre-line keeps the line ends and collapses the spaces, also those at a line end.
TEST_F(ChapterWhitespaceTest, PreLineKeepsLinesAndCollapsesSpaces) {
  makeParser(".verse { white-space: pre-line; }\n");
  open("p", "verse");
  text("one   two  \n   three");
  text("\nfour");
  close("p");
  para("x   y");
  finish();
  const auto lines = allLines();
  ASSERT_EQ(lines.size(), 4u);
  EXPECT_EQ(lines[0], (std::vector<std::string>{"one", "two"}));
  EXPECT_EQ(lines[1], (std::vector<std::string>{"three"}));
  EXPECT_EQ(lines[2], (std::vector<std::string>{"four"}));
  EXPECT_EQ(lines[3], (std::vector<std::string>{"x", "y"}));
}

// In a table cell a pre-line line end is a space: the cell's text stays in the row.
TEST_F(ChapterWhitespaceTest, PreLineInATableCellStaysInTheRow) {
  makeParser("td { white-space: pre-line; }\n");
  open("table");
  open("tr");
  open("td");
  text("\n  left\n  more\n");
  close("td");
  open("td");
  text("right");
  close("td");
  close("tr");
  close("table");
  finish();
  // The first line of each cell, with its y.
  std::vector<std::pair<std::string, int>> firsts;
  for (const auto& page : pageObjects) {
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      firsts.emplace_back(block.wordText(0), element->yPos);
    }
  }
  ASSERT_EQ(firsts.size(), 2u);
  EXPECT_EQ(firsts[0].first, "left");
  EXPECT_EQ(firsts[1].first, "right");
  EXPECT_EQ(firsts[0].second, firsts[1].second);
}

// pre and pre-wrap in a table cell: a line end is a space too, so the text stays in its cell and row.
TEST_F(ChapterWhitespaceTest, PreInATableCellStaysInTheRow) {
  for (const char* mode : {"pre", "pre-wrap"}) {
    pageObjects.clear();
    pages.clear();
    makeParser(std::string("td { white-space: ") + mode + "; }\n");
    open("table");
    open("tr");
    open("td");
    text("left\nmore");
    close("td");
    open("td");
    text("right");
    close("td");
    close("tr");
    close("table");
    finish();
    std::vector<std::pair<std::string, int>> firsts;
    for (const auto& page : pageObjects) {
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        firsts.emplace_back(static_cast<const PageLine&>(*element).getBlock()->wordText(0), element->yPos);
      }
    }
    ASSERT_EQ(firsts.size(), 2u) << mode;
    EXPECT_EQ(firsts[0].first, "left") << mode;
    EXPECT_EQ(firsts[1].first, "right") << mode;
    EXPECT_EQ(firsts[0].second, firsts[1].second) << mode;
  }
}

// Greek list markers when the reader font has Greek letters, numbers when it does not.
TEST_F(ChapterWhitespaceTest, GreekMarkersFollowTheFont) {
  for (const bool greek : {true, false}) {
    pageObjects.clear();
    pages.clear();
    renderer.greekFont = greek;
    makeParser("ol { list-style-type: lower-greek; }\n");
    open("ol");
    open("li");
    text("one");
    close("li");
    open("li");
    text("two");
    close("li");
    close("ol");
    finish();
    const auto lines = allLines();
    ASSERT_EQ(lines.size(), 2u) << greek;
    EXPECT_EQ(lines[0][0], greek ? "α." : "1.");
    EXPECT_EQ(lines[1][0], greek ? "β." : "2.");
  }
}

TEST_F(ChapterWhitespaceTest, NormalOverridesInheritedPre) {
  makeParser(".plain { white-space: normal; }\n");
  open("pre");
  open("span", "plain");
  text("a   b\nc");
  close("span");
  close("pre");
  finish();
  const auto lines = allLines();
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0], (std::vector<std::string>{"a", "b", "c"}));
}

TEST_F(ChapterPagingTest, ShadedBlockGetsALightGrayPanelBehindEachLine) {
  makeParser(".note { background-color: #e0e0e0; }\n");
  para("before");
  para("shaded text", "note");
  finish();
  ASSERT_EQ(pageObjects.size(), 1u);
  int grayPanels = 0;
  bool panelPrecedesShadedLine = false;
  const auto& elements = pageObjects[0]->elements;
  for (size_t i = 0; i < elements.size(); ++i) {
    if (elements[i]->getTag() != TAG_PageBox) continue;
    if (static_cast<const PageBox&>(*elements[i]).fillKind() != PageBox::FILL_LIGHT_GRAY) continue;
    ++grayPanels;
    if (i + 1 < elements.size() && elements[i + 1]->getTag() == TAG_PageLine) {
      const auto& block = *static_cast<const PageLine&>(*elements[i + 1]).getBlock();
      panelPrecedesShadedLine = block.wordCount() > 0 && std::string(block.wordText(0)) == "shaded";
    }
  }
  EXPECT_EQ(grayPanels, 1);
  EXPECT_TRUE(panelPrecedesShadedLine);
}

class ChapterTableBorderTest : public ChapterPagingTest {
 protected:
  void table(const char* borderAttr, const char* tableClass = nullptr) {
    const XML_Char* bordered[] = {"border", borderAttr, nullptr};
    const XML_Char* classed[] = {"class", tableClass, nullptr};
    const XML_Char* none[] = {nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "table", borderAttr ? bordered : (tableClass ? classed : none));
    open("tr");
    open("td");
    text("left");
    close("td");
    open("td");
    text("right");
    close("td");
    close("tr");
    close("table");
  }
  int count(const PageElementTag tag) const {
    int n = 0;
    for (const auto& page : pageObjects) {
      for (const auto& element : page->elements) n += element->getTag() == tag;
    }
    return n;
  }
};

// An inline-block box is as wide as its text, also when the last word is enlarged.
TEST_F(ChapterTableBorderTest, AnInlineBlockBoxHoldsAnEnlargedLastWord) {
  makeParser("div { display: inline-block; border: 1px solid black; } span { font-size: 200%; }\n");
  open("div");
  text("a ");
  open("span");
  text("big");
  close("span");
  close("div");
  finish();
  ASSERT_EQ(count(TAG_PageBox), 1);
  int right = 0;
  int wordRight = 0;
  for (const auto& element : pageObjects[0]->elements) {
    if (element->getTag() == TAG_PageBox) right = element->xPos + static_cast<const PageBox&>(*element).getWidth();
    if (element->getTag() == TAG_PageLine) {
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      wordRight = element->xPos + block.wordXpos(block.wordCount() - 1) + 3 * 8 * 2;  // "big" at double size
    }
  }
  EXPECT_GE(right, wordRight);
}

TEST_F(ChapterTableBorderTest, BorderAttributeFramesEveryCell) {
  makeParser("");
  table("1");
  finish();
  EXPECT_EQ(count(TAG_PageBox), 2);
  EXPECT_EQ(count(TAG_PageHorizontalRule), 0);
  EXPECT_EQ(pageOf("left"), 0);
  EXPECT_EQ(pageOf("right"), 0);
}

TEST_F(ChapterTableBorderTest, CssTableBorderFramesEveryCell) {
  makeParser(".grid { border: 1px solid black; }\n");
  table(nullptr, "grid");
  finish();
  EXPECT_EQ(count(TAG_PageBox), 2);
}

TEST_F(ChapterTableBorderTest, UnborderedTableKeepsRowRule) {
  makeParser("");
  table(nullptr);
  finish();
  EXPECT_EQ(count(TAG_PageBox), 0);
  EXPECT_EQ(count(TAG_PageHorizontalRule), 1);
}

namespace {
using RectFills = std::vector<GfxRenderer::RectFill>;

RectFills guidelinesOf(const GfxRenderer& renderer, const std::vector<std::unique_ptr<Page>>& pages, const int width) {
  renderer.lines.clear();
  for (const auto& page : pages) page->renderGuidelines(renderer, 0, 0, 0, width);
  return renderer.lines;
}
}  // namespace

TEST(ReadingGuidelines, SitAQuarterEmBelowTheBaselineWhateverTheLetters) {
  GfxRenderer renderer;
  Page page;
  const auto addLine = [&page](const std::vector<std::string>& words, const int16_t y, const BlockStyle& style = {}) {
    auto block = std::make_unique<TextBlock>(words, std::vector<int16_t>(words.size()),
                                             std::vector<EpdFontFamily::Style>(words.size()), std::vector<uint8_t>{},
                                             std::vector<uint16_t>{}, style);
    page.elements.push_back(std::make_unique<PageLine>(std::move(block), style.leftInset(), y));
  };
  BlockStyle heading;
  heading.noGuideline = true;
  BlockStyle panel;
  panel.inkMode = CssInkMode::Inverted;
  BlockStyle quote;
  quote.marginLeft = 20;
  quote.paddingRight = 30;
  addLine({"Title"}, 0, heading);
  addLine({"aaa"}, 20);
  addLine({" ", "\u2003", "\u3000"}, 40);  // blank paragraph
  addLine({"gjp", "\u00c9"}, 60);
  addLine({" ", "a"}, 80, quote);
  addLine({"white"}, 100, panel);

  page.renderGuidelines(renderer, 0, 10, 100, 200);
  const int below = renderer.getFontAscenderSize(0) + 4;  // the fixture's em is 16
  EXPECT_EQ(renderer.lines,
            (RectFills{{10, 120 + below, 200, 1}, {10, 160 + below, 200, 1}, {30, 180 + below, 150, 1}}));
}

TEST(ReadingGuidelines, StopAtTheScreenEdge) {
  GfxRenderer renderer;
  Page page;
  BlockStyle wide;
  wide.marginRight = -50;
  auto block = std::make_unique<TextBlock>(std::vector<std::string>{"aaa"}, std::vector<int16_t>(1),
                                           std::vector<EpdFontFamily::Style>(1), std::vector<uint8_t>{},
                                           std::vector<uint16_t>{}, wide);
  page.elements.push_back(std::make_unique<PageLine>(std::move(block), 0, 0));
  page.renderGuidelines(renderer, 0, 10, 0, renderer.getScreenWidth() - 20);
  ASSERT_EQ(renderer.lines.size(), 1u);
  EXPECT_EQ(renderer.lines[0].x + renderer.lines[0].width, renderer.getScreenWidth());
}

TEST(ReadingGuidelines, FollowTheBaselineOfALineWithRuby) {
  const GfxRenderer renderer;
  const TextBlock plain({"word"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle());
  const TextBlock ruby({"word"}, {0}, {EpdFontFamily::REGULAR}, {}, {}, BlockStyle(), {"ruby"});
  EXPECT_GT(ruby.guidelineOffset(renderer, 0, false), plain.guidelineOffset(renderer, 0, false));
  // Furigana off: the line is drawn without its room.
  EXPECT_EQ(ruby.guidelineOffset(renderer, 0, true), plain.guidelineOffset(renderer, 0, false));
}

TEST_F(ChapterPagingTest, GuidelinesSkipEveryHeadingLine) {
  makeParser("");
  for (const char* tag : {"h1", "h2", "h3", "h4", "h5", "h6"}) {
    open(tag);
    text("Title");
    open("br");
    close("br");
    text("subtitle");
    open("div");
    text("nested");
    close("div");
    close(tag);
  }
  para("body");
  finish();
  EXPECT_EQ(guidelinesOf(renderer, pageObjects, parser->viewportWidth).size(), 1u);
}

TEST_F(ChapterTableBorderTest, GuidelinesSkipTables) {
  makeParser("");
  table("1");
  para("body");
  finish();
  EXPECT_EQ(guidelinesOf(renderer, pageObjects, parser->viewportWidth).size(), 1u);
}

TEST_F(ChapterTableBorderTest, GuidelinesSkipStackedTableCells) {
  makeParser("");
  open("table");
  open("tr");
  open("td");
  text("only column");
  close("td");
  close("tr");
  close("table");
  para("body");
  finish();
  EXPECT_EQ(guidelinesOf(renderer, pageObjects, parser->viewportWidth).size(), 1u);
}

TEST_F(ChapterPagingTest, GuidelinesStartBesideADropCap) {
  makeParser("p.opener::first-letter { font-size: 300%; }\n");
  std::string words = "The";
  for (int i = 0; i < 150; ++i) words += " cat";
  open("p", "opener");
  text(words.c_str());
  close("p");
  finish();
  const RectFills fills = guidelinesOf(renderer, pageObjects, parser->viewportWidth);
  ASSERT_GT(fills.size(), 4u);
  const int indent = fills.front().x;
  EXPECT_GT(indent, 0);
  EXPECT_EQ(fills[1].x, indent);
  EXPECT_EQ(fills.back().x, 0);
  for (const auto& fill : fills) EXPECT_EQ(fill.x + fill.width, fills.front().x + fills.front().width);
}

TEST_F(ChapterPagingTest, GuidelinesOfTheNextParagraphIgnoreADropCap) {
  makeParser("p.opener::first-letter { font-size: 300%; }\n.end { text-align: right; }\n");
  open("p", "opener");
  text("The cat");
  close("p");
  open("p", "end");
  text("end");
  close("p");
  finish();
  const RectFills fills = guidelinesOf(renderer, pageObjects, parser->viewportWidth);
  ASSERT_EQ(fills.size(), 2u);
  EXPECT_GT(fills[0].x, 0);
  EXPECT_EQ(fills[1].x, 0);
}

TEST_F(ChapterPagingTest, NestedEmSpansCompoundTheirSizes) {
  makeParser(".s { font-size: 0.75em; }\n.r { font-size: 0.75rem; }\n");
  open("p");
  open("span", "s");
  text("outer ");
  open("span", "s");
  text("inner ");
  close("span");
  open("span", "r");
  text("rooted");
  close("span");
  close("span");
  close("p");
  finish();
  ASSERT_EQ(pageObjects.size(), 1u);
  std::vector<std::pair<std::string, uint16_t>> fonts;
  for (const auto& element : pageObjects[0]->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    for (uint16_t w = 0; w < block.wordCount(); ++w) fonts.emplace_back(block.wordText(w), block.wordFontScale(w));
  }
  ASSERT_EQ(fonts.size(), 3u);
  EXPECT_EQ(fonts[0].second, 192);  // 0.75 of the body
  EXPECT_EQ(fonts[1].second, 160);  // 0.75 x 0.75 = 0.5625, snapped to the nearest 1/8
  EXPECT_EQ(fonts[2].second, 192);  // rem ignores the sized ancestor
}

// <br> section breaks: y position of the first line holding `word`.
class ChapterBreakSpacingTest : public ChapterPagingTest {
 protected:
  int yOf(const std::string& word) const {
    for (const auto& page : pageObjects) {
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& block = *static_cast<const PageLine&>(*element).getBlock();
        for (uint16_t i = 0; i < block.wordCount(); ++i) {
          if (word == block.wordText(i)) return element->yPos;
        }
      }
    }
    return -1;
  }
  void br() {
    const XML_Char* none[] = {nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "br", none);
    ChapterHtmlReader::endElement(&parser->reader_, "br");
  }
};

TEST_F(ChapterBreakSpacingTest, LeadingBreakDoesNotAddBlankSpace) {
  makeParser("");
  open("div");
  br();
  text("first");
  close("div");
  finish();
  EXPECT_EQ(yOf("first"), 0);
}

TEST_F(ChapterBreakSpacingTest, RepeatedSectionBreaksEachAddOneLine) {
  makeParser("");
  open("div");
  text("a");
  br();
  text("b");
  br();
  br();
  text("c");
  br();
  br();
  br();
  text("d");
  close("div");
  finish();
  const int line = yOf("b") - yOf("a");
  const int gap = yOf("c") - yOf("b") - line;  // the one blank line two <br>s leave
  ASSERT_GT(line, 0);
  ASSERT_GT(gap, 0);
  EXPECT_EQ(yOf("d") - yOf("c"), line + 2 * gap);
}

int lineY(const Page& page) {
  const auto line = std::find_if(page.elements.begin(), page.elements.end(),
                                 [](const auto& element) { return element->getTag() == TAG_PageLine; });
  return line == page.elements.end() ? -1 : (*line)->yPos;
}

// A link is tapped where its word is drawn: on a line with an enlarged word that is lower, and an enlarged link is
// covered in full.
TEST_F(ChapterWidowOrphanTest, LinksFollowEnlargedWords) {
  makeParser("span { font-size: 200%; }\n", 400);
  const XML_Char* link[] = {"href", "notes.xhtml#n1", nullptr};
  open("p");
  text("one ");
  ChapterHtmlReader::startElement(&parser->reader_, "a", link);
  text("two");
  close("a");
  text(" ");
  open("span");
  ChapterHtmlReader::startElement(&parser->reader_, "a", link);
  text("big");
  close("a");
  close("span");
  close("p");
  finish();
  ASSERT_EQ(pageObjects.size(), 1u);
  const Page& page = *pageObjects[0];
  ASSERT_EQ(page.links.size(), 2u);
  const int line = lineY(page);
  // The enlarged word moves the line down by one ascender (12 px); lines are 16 px high here.
  EXPECT_EQ(page.links[0].y, line + 12);
  EXPECT_EQ(page.links[0].height, 16);
  EXPECT_EQ(page.links[1].y, line);
  EXPECT_EQ(page.links[1].height, 12 + 16);
}

TEST_F(ChapterWidowOrphanTest, LinksMakeRoomForFuriganaOnlyWhenItIsShown) {
  for (const bool furigana : {true, false}) {
    pageObjects.clear();
    makeParser("", 400);
    parser->furiganaEnabled = furigana;
    open("p");
    const XML_Char* link[] = {"href", "notes.xhtml#n1", nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "a", link);
    open("ruby");
    text("\u6F22");
    open("rt");
    text("\u304B");
    close("rt");
    close("ruby");
    close("a");
    close("p");
    finish();
    ASSERT_EQ(pageObjects.size(), 1u);
    ASSERT_EQ(pageObjects[0]->links.size(), 1u);
    // Half an ascender above the line.
    EXPECT_EQ(pageObjects[0]->links[0].y, lineY(*pageObjects[0]) + (furigana ? 6 : 0)) << furigana;
  }
}

// A lone first line that carries a footnote link is NOT moved: its link rectangle and footnote
// were recorded against this page, so it gets an ordinary break and both stay consistent.
TEST_F(ChapterWidowOrphanTest, OrphanWithFootnoteLinkIsNotCarried) {
  makeParser("", FIVE_LINES);
  lines("p", 'a', 4);
  open("p");
  const XML_Char* link[] = {"href", "notes.xhtml#n1", nullptr};
  ChapterHtmlReader::startElement(&parser->reader_, "a", link);
  text(lineWord('b', 1).c_str());
  close("a");
  for (int n = 2; n <= 3; ++n) text((" " + lineWord('b', n)).c_str());
  close("p");
  finish();
  EXPECT_EQ(pageOfLine('b', 1), 0);  // stayed: the carry refused a line with a link
  EXPECT_EQ(pageOfLine('b', 2), 1);
  ASSERT_GE(pageObjects.size(), 2u);
  ASSERT_EQ(pageObjects[0]->links.size(), 1u);
  EXPECT_LT(pageObjects[0]->links[0].y, FIVE_LINES);
  ASSERT_EQ(pageObjects[0]->footnotes.size(), 1u);
  EXPECT_EQ(pageObjects[1]->footnotes.size(), 0u);
  ASSERT_EQ(parser->sectionFootnoteData.size(), 1u);
  EXPECT_EQ(parser->sectionFootnoteData[0].first, 0);  // recorded on the page its anchor is on
}

// The way back in front of a note stands behind the marker of its list item only.
TEST_F(ChapterWidowOrphanTest, AWayBackInAListIsNotANote) {
  makeParser("", FIVE_LINES);
  const auto link = [&](const char* label) {
    const XML_Char* attributes[] = {"href", "chapter.xhtml#r1", nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "a", attributes);
    text(label);
    close("a");
  };
  open("ol");
  open("li");
  link("[1]");
  text(" note");
  link("[2]");
  close("li");
  open("li");
  open("p");
  text("\xE3\x80\x80[");
  link("[3]");
  text(" note");
  close("p");
  close("li");
  close("ol");
  open("p");  // two ways back, then a reference
  text("^ ");
  open("sup");
  link("a");
  text(", ");
  link("b");
  close("sup");
  text(" note");
  link("[4]");
  close("p");
  open("p");  // another link at the start
  link("Chapter");
  link("[5]");
  close("p");
  finish();
  std::vector<bool> notes;
  for (const auto& page : pageObjects) {
    for (const auto& l : page->links) notes.push_back(l.note);
  }
  EXPECT_EQ(notes, (std::vector<bool>{false, true, false, false, false, true, false, true}));
}

// A link higher up the page does not block carrying the plain lines below it, and its rectangle
// stays on the page it was drawn on.
TEST_F(ChapterWidowOrphanTest, LinkAboveTheCarryStaysOnItsPage) {
  makeParser("", FIVE_LINES);
  open("p");
  const XML_Char* link[] = {"href", "notes.xhtml#n1", nullptr};
  ChapterHtmlReader::startElement(&parser->reader_, "a", link);
  text(lineWord('a', 1).c_str());
  close("a");
  for (int n = 2; n <= 4; ++n) text((" " + lineWord('a', n)).c_str());
  close("p");
  lines("p", 'b', 3);
  finish();
  EXPECT_EQ(pageOfLine('b', 1), 1);  // orphan carried
  ASSERT_GE(pageObjects.size(), 2u);
  ASSERT_EQ(pageObjects[0]->links.size(), 1u);
  EXPECT_EQ(pageObjects[1]->links.size(), 0u);
  ASSERT_EQ(parser->sectionFootnoteData.size(), 1u);
  EXPECT_EQ(parser->sectionFootnoteData[0].first, 0);
}

// Which page lists a footnote. The rule for all: the page where the text of its reference starts.
class ChapterFootnotePageTest : public ChapterWidowOrphanTest {
 protected:
  void openLink() {
    const XML_Char* link[] = {"href", "#note", nullptr};
    ChapterHtmlReader::startElement(&parser->reader_, "a", link);
  }
  void link(const char* label) {
    openLink();
    text(label);
    close("a");
  }
  void words(const int count) {
    for (int i = 0; i < count; ++i) text("word ");
  }
  void lineBreak() {
    open("br");
    close("br");
  }
  // Each page lists its notes, and the chapter's list has the same ones on the same pages.
  void expectNotes(const std::vector<std::pair<int, std::string>>& expected) {
    std::vector<std::pair<int, std::string>> onPages, inChapter;
    for (size_t p = 0; p < pageObjects.size(); ++p) {
      for (const auto& note : pageObjects[p]->footnotes) onPages.emplace_back(static_cast<int>(p), note.number);
    }
    for (const auto& [page, note] : parser->sectionFootnoteData) inChapter.emplace_back(page, note.number);
    EXPECT_EQ(onPages, expected);
    EXPECT_EQ(inChapter, expected);
  }
  int firstLinkPage() const {
    for (size_t p = 0; p < pageObjects.size(); ++p) {
      if (!pageObjects[p]->links.empty()) return static_cast<int>(p);
    }
    return -1;
  }
};

// Words divided at a line end used to push a footnote to the page before its reference.
TEST_F(ChapterFootnotePageTest, AfterHyphenatedWords) {
  int laterPages = 0;
  for (int count = 10; count < 60; ++count) {
    SCOPED_TRACE(count);
    pages.clear();
    pageObjects.clear();
    makeParser("", FIVE_LINES);
    parser->hyphenationEnabled = true;
    parser->currentTextBlock = std::make_unique<ParsedText>(true);
    open("p");
    for (int i = 0; i < count; ++i) text("abcdef\xC2\xADghilmn ");
    text("word");
    link("1");
    text(" ");
    words(60);
    close("p");
    finish();
    const int page = firstLinkPage();
    laterPages += page > 0;
    expectNotes({{page, "1"}});
  }
  EXPECT_GT(laterPages, 0);
}

// Every line of the first link used to be able to take the entry of the second one.
TEST_F(ChapterFootnotePageTest, TwoLinksToTheSameNote) {
  makeParser("", FIVE_LINES);
  open("p");
  openLink();
  for (int n = 1; n <= 2; ++n) text((lineWord('a', n) + " ").c_str());
  close("a");
  for (int n = 3; n <= 7; ++n) text((lineWord('a', n) + " ").c_str());
  link("2");
  close("p");
  finish();
  ASSERT_EQ(pageObjects.size(), 2u);
  EXPECT_EQ(pageObjects[0]->links.size(), 2u);
  ASSERT_EQ(pageObjects[0]->footnotes.size(), 1u);
  EXPECT_STRNE(pageObjects[0]->footnotes[0].number, "2");
  ASSERT_EQ(pageObjects[1]->footnotes.size(), 1u);
  EXPECT_STREQ(pageObjects[1]->footnotes[0].number, "2");
}

// A link over two pages is listed once.
TEST_F(ChapterFootnotePageTest, LongLinkIsListedWhereItStarts) {
  makeParser("", FIVE_LINES);
  open("p");
  openLink();
  for (int n = 1; n <= 8; ++n) text((lineWord('a', n) + " ").c_str());
  close("a");
  close("p");
  finish();
  ASSERT_EQ(pageObjects.size(), 2u);
  EXPECT_FALSE(pageObjects[1]->links.empty());
  EXPECT_EQ(pageObjects[0]->footnotes.size(), 1u);
  EXPECT_TRUE(pageObjects[1]->footnotes.empty());
  EXPECT_EQ(parser->sectionFootnoteData.size(), 1u);
}

// A break or a block inside the link lays out its first line before </a>.
TEST_F(ChapterFootnotePageTest, BreakInsideTheLink) {
  for (const bool inside : {true, false}) {
    for (int count = 1; count < 80; count += 7) {
      SCOPED_TRACE(std::to_string(inside) + " " + std::to_string(count));
      pages.clear();
      pageObjects.clear();
      makeParser("", FIVE_LINES);
      open("p");
      text("See ");
      openLink();
      text("1");
      if (inside) lineBreak();
      close("a");
      if (!inside) lineBreak();
      words(count);
      close("p");
      finish();
      expectNotes({{0, "1"}});
    }
  }
}

TEST_F(ChapterFootnotePageTest, BreakInsideTheLinkKeepsTheWholeLabel) {
  makeParser("", FIVE_LINES);
  open("p");
  openLink();
  text("[1");
  lineBreak();
  text("2]");
  close("a");
  close("p");
  finish();
  expectNotes({{0, "12"}});
}

// A drop cap has no link area, so a link on that letter alone keeps it in the text.
TEST_F(ChapterFootnotePageTest, LinkOnTheDropCapLetter) {
  for (const bool wholeWord : {false, true}) {
    SCOPED_TRACE(wholeWord);
    pages.clear();
    pageObjects.clear();
    makeParser("p::first-letter { font-size: 300%; float: left; }", FIVE_LINES);
    open("p");
    link(wholeWord ? "When" : "W");
    text(wholeWord ? " " : "hen ");
    words(80);
    close("p");
    finish();
    ASSERT_GT(pageObjects.size(), 1u);
    EXPECT_EQ(firstLinkPage(), 0);
    expectNotes({{0, wholeWord ? "When" : "W"}});
  }
}

// The lines of a block that is kept together are placed when it ends, maybe on the next page.
TEST_F(ChapterFootnotePageTest, BlockKeptTogether) {
  makeParser("div { page-break-inside: avoid; }", FIVE_LINES);
  lines("p", 'a', 3);
  open("div");
  link("1");
  text(" ");
  for (int n = 1; n <= 3; ++n) text((lineWord('b', n) + " ").c_str());
  close("div");
  finish();
  ASSERT_EQ(firstLinkPage(), 1);
  expectNotes({{1, "1"}});
}

// A chapter is never saved without a picture that there was no memory for, and the tags after the picture still match
// theirs.
class ChapterPictureMemoryTest : public ChapterPagingTest {
 protected:
  // Shows a picture after a line of text, with the given allocation failing. False when the picture
  // needs fewer allocations.
  bool showPicture(const uint8_t width, const uint8_t height, const int allocation) {
    makeParser("", 100);
    parser->epub = std::make_shared<Epub>();
    parser->epub->imageBytes = {'G', 'I', 'F', '8', '9', 'a', width, 0, height, 0};
    Epub::enableGifProbeForTest = true;
    const XML_Char* attributes[] = {"src", "picture.gif", nullptr};
    open("div");
    text("before ");
    const int depth = parser->reader_.depth();
    failingAllocation = allocation;
    EXPECT_NO_THROW(ChapterHtmlReader::startElement(&parser->reader_, "img", attributes));
    const bool failed = failingAllocation == 0;
    failingAllocation = 0;
    EXPECT_EQ(parser->reader_.depth(), depth + 1) << "allocation " << allocation;
    close("img");
    text(" after");
    close("div");
    EXPECT_EQ(parser->reader_.depth(), 0) << "allocation " << allocation;
    const bool saved = parser->finishParse();
    const auto pictures = std::count_if(pageObjects.begin(), pageObjects.end(), [](const auto& page) {
      return std::any_of(page->elements.begin(), page->elements.end(),
                         [](const auto& element) { return element->getTag() == TAG_PageImage; });
    });
    EXPECT_TRUE(!saved || pictures == 1) << "allocation " << allocation;
    pageObjects.clear();
    pages.clear();
    return failed;
  }
  void TearDown() override {
    failingAllocation = 0;
    Epub::enableGifProbeForTest = false;
  }
};

TEST_F(ChapterPictureMemoryTest, PictureInTheText) {
  int allocation = 1;
  while (showPicture(20, 20, allocation)) ++allocation;
  EXPECT_GT(allocation, 3);  // at least the page, the block and the page element
}

TEST_F(ChapterPictureMemoryTest, PictureThatMovesToTheNextPage) {
  int allocation = 1;
  while (showPicture(20, 90, allocation)) ++allocation;
  EXPECT_GT(allocation, 4);
}

TEST_F(ChapterPictureMemoryTest, PictureOnItsOwnPage) {
  int allocation = 1;
  while (showPicture(200, 255, allocation)) ++allocation;
  EXPECT_GT(allocation, 5);
}

// Lays a chapter out in steps, as the section build does, with one allocation failing.
class ChapterMemoryTest : public ChapterPagingTest {
 protected:
  struct Build {
    bool saved = false;
    bool failed = false;
    std::vector<std::string> pages;
    std::vector<size_t> pagesAfterStep;  // a build suspended after a step saves these pages
  };

  ChapterHtmlSlimParser::ParseStatus parseToEnd() {
    auto status = ChapterHtmlSlimParser::ParseStatus::More;
    while (status == ChapterHtmlSlimParser::ParseStatus::More) status = parser->parseStep();
    return status;
  }

  Build build(const std::string& css, const int allocation) {
    Build result;
    pages.clear();
    pageObjects.clear();
    pages.clear();
    makeParser(css, 100);
    EXPECT_TRUE(parser->beginParse());
    failingAllocation = allocation;
    auto status = ChapterHtmlSlimParser::ParseStatus::More;
    EXPECT_NO_THROW({
      while (status == ChapterHtmlSlimParser::ParseStatus::More) {
        status = parser->parseStep();
        if (status == ChapterHtmlSlimParser::ParseStatus::More) result.pagesAfterStep.push_back(pageObjects.size());
      }
      result.saved = status == ChapterHtmlSlimParser::ParseStatus::Done && parser->finishParse();
    }) << "allocation "
       << allocation;
    result.failed = failingAllocation == 0;
    failingAllocation = 0;
    for (size_t i = 0; i < pages.size(); ++i) {
      std::string page;
      for (const auto& word : pages[i]) page += word + " ";
      for (const auto& element : pageObjects[i]->elements) page += std::to_string(element->getTag()) + " ";
      result.pages.push_back(std::move(page));
    }
    return result;
  }

  void writeChapter(const std::string& html) {
    filepath = caseDir() + "/chapter.xhtml";
    HalFile file;
    ASSERT_TRUE(file.open(filepath.c_str(), "wb"));
    ASSERT_EQ(file.write(html.data(), html.size()), html.size());
  }

  // A build that fails is fine, one that saves pages with something missing is not.
  void expectNoGaps(const std::string& body, const std::string& css = "") {
    writeChapter("<html><body>" + body + "</body></html>");
    const Build whole = build(css, 0);
    ASSERT_TRUE(whole.saved);
    ASSERT_GT(whole.pages.size(), 1u);
    ASSERT_FALSE(whole.pagesAfterStep.empty());
    for (const int inARow : {1, 2, 8}) {
      failuresInARow = inARow;
      bool failed = true;
      for (int allocation = 1; failed; ++allocation) {
        SCOPED_TRACE("allocation " + std::to_string(allocation) + ", " + std::to_string(inARow) + " in a row");
        const Build low = build(css, allocation);
        failed = low.failed;
        if (low.saved) {
          EXPECT_EQ(low.pages, whole.pages);
        }
        const size_t kept = low.pagesAfterStep.empty() ? 0 : low.pagesAfterStep.back();
        ASSERT_LE(kept, whole.pages.size());
        for (size_t page = 0; page < kept; ++page) EXPECT_EQ(low.pages[page], whole.pages[page]) << "page " << page;
      }
    }
  }

  static std::string repeat(const std::string& part, const int count) {
    std::string all;
    for (int i = 0; i < count; ++i) all += part;
    return all;
  }

  void TearDown() override {
    failingAllocation = 0;
    failuresInARow = 1;
    plainPageNewFails = true;
    xmlAllocationsLeft = INT_MAX;
  }

  static inline int xmlAllocationsLeft = INT_MAX;
  static void* xmlMalloc(const size_t size) { return xmlAllocationsLeft-- > 0 ? std::malloc(size) : nullptr; }
  static void* xmlRealloc(void* old, const size_t size) {
    return xmlAllocationsLeft-- > 0 ? std::realloc(old, size) : nullptr;
  }
};

// The section build deletes the chapter HTML after an Error, and must keep it after an OutOfMemory.
TEST_F(ChapterMemoryTest, OnlyDamagedHtmlIsAnError) {
  writeChapter("<html><body><p>text</p><p>cut sho");
  makeParser("");
  ASSERT_TRUE(parser->beginParse());
  EXPECT_EQ(parseToEnd(), ChapterHtmlSlimParser::ParseStatus::Error);

  writeChapter("<html><body>" + repeat("<p>some words of text</p>", 60) + "</body></html>");
  int outOfMemory = 0;
  for (int allocation = 1; allocation <= 20; ++allocation) {
    makeParser("", 100);
    ASSERT_TRUE(parser->beginParse());
    failingAllocation = allocation;
    const auto status = parseToEnd();
    failingAllocation = 0;
    EXPECT_NE(status, ChapterHtmlSlimParser::ParseStatus::Error) << "allocation " << allocation;
    if (status == ChapterHtmlSlimParser::ParseStatus::OutOfMemory) ++outOfMemory;
  }
  EXPECT_GT(outOfMemory, 0);
}

TEST_F(ChapterMemoryTest, FailedCardReadIsNotAnError) {
  writeChapter("<!DOCTYPE html><html><body>" + repeat("<p>some words of text</p>", 200) + "</body></html>");
  for (const int reads : {0, 1, 2}) {
    makeParser("");
    ASSERT_TRUE(parser->beginParse());
    HalFileTest::readsUntilFailure = reads;
    EXPECT_EQ(parseToEnd(), ChapterHtmlSlimParser::ParseStatus::ReadError) << reads << " reads";
    HalFileTest::readsUntilFailure = -1;
  }
  makeParser("");
  ASSERT_TRUE(parser->beginParse());
  HalFileTest::seeksUntilFailure = 0;
  EXPECT_EQ(parseToEnd(), ChapterHtmlSlimParser::ParseStatus::ReadError) << "the seek past the DOCTYPE";
  HalFileTest::seeksUntilFailure = -1;
}

TEST_F(ChapterMemoryTest, XmlParserOutOfMemoryIsNotAnError) {
  writeChapter("<!DOCTYPE html><html><body>" + repeat("<p class=\"one\" id=\"two\">text</p>", 60) + "</body></html>");
  const XML_Memory_Handling_Suite memory = {xmlMalloc, xmlRealloc, std::free};
  auto status = ChapterHtmlSlimParser::ParseStatus::OutOfMemory;
  int allocations = 0;
  for (; status != ChapterHtmlSlimParser::ParseStatus::Done; ++allocations) {
    makeParser("");
    ASSERT_TRUE(parser->beginParse());
    XML_ParserFree(parser->reader_.parser_);
    parser->reader_.parser_ = XML_ParserCreate_MM(nullptr, &memory, nullptr);
    xmlAllocationsLeft = allocations;
    status = parseToEnd();
    xmlAllocationsLeft = INT_MAX;
    ASSERT_NE(status, ChapterHtmlSlimParser::ParseStatus::Error) << allocations << " allocations";
    parser.reset();
  }
  EXPECT_GT(allocations, 3);
}

TEST_F(ChapterMemoryTest, Paragraphs) { expectNoGaps(repeat("<p>some words of text</p>", 60)); }

TEST_F(ChapterMemoryTest, LongParagraph) { expectNoGaps("<p>" + repeat("several words of text ", 200) + "</p>"); }

TEST_F(ChapterMemoryTest, HorizontalRules) { expectNoGaps(repeat("<p>text</p><hr/>", 80)); }

TEST_F(ChapterMemoryTest, TableRows) {
  expectNoGaps(
      repeat("<table border=\"1\"><tr><td>one</td><td>two</td></tr><tr><td>three</td><td>four</td></tr></table>"
             "caption",
             12));
}

TEST_F(ChapterMemoryTest, TextAroundTables) {
  plainPageNewFails = false;
  expectNoGaps(repeat("<p>before</p><table><caption>title</caption><tr>loose<td>one</td></tr></table>after", 18));
}

TEST_F(ChapterMemoryTest, Lists) { expectNoGaps(repeat("<ol><li>one</li><li><p>two</p></li></ol>", 30)); }

TEST_F(ChapterMemoryTest, FramesAndPanels) {
  expectNoGaps(
      repeat("<div class=\"box\"><div class=\"box\"><p>text</p></div></div><h2 class=\"panel\">title</h2>", 14),
      ".box { border: 1px solid black; }\n.panel { color: white; background-color: black; }\n");
}

// A long paragraph is laid out in parts, and the text after a frame starts with the style of a block laid out before.
TEST_F(ChapterMemoryTest, CharacterSpacingIsAddedOnce) {
  writeChapter("<html><body><div class=\"wide\"><p>" + repeat("several words of text ", 500) +
               "</p><div class=\"box\">one</div>two<hr/>three</div></body></html>");
  for (const int spacing : {-2, 1, 2}) {
    pageObjects.clear();
    pages.clear();
    makeParser(".wide { letter-spacing: 3px; }\n.box { border: 1px solid black; }\n");
    parser->setTextSpacing(static_cast<int8_t>(spacing), 100);
    ASSERT_TRUE(parser->parseAndBuildPages());
    std::set<int> used;
    for (const auto& page : pageObjects) {
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        used.insert(static_cast<const PageLine&>(*element).getBlock()->getBlockStyle().letterSpacing);
      }
    }
    EXPECT_EQ(used, std::set<int>{3 + spacing});
  }
}

}  // namespace

TEST(TextSpacingLayout, UsesShapingMemoOnlyForParagraphsWithIndicText) {
  GfxRenderer renderer;
  for (const char* word : {"office", "שָׁלוֹם", "कि", "漢कि"}) {
    ParsedText text;
    text.addWord(word, EpdFontFamily::REGULAR);
    const unsigned before = GfxRenderer::shapingMemoStarts;
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> block, auto) {
      EXPECT_TRUE(block->valid());
      ++lines;
    });
    EXPECT_GT(lines, 0u);
    const bool indic = std::strstr(word, "कि") != nullptr;
    EXPECT_EQ(GfxRenderer::shapingMemoStarts - before, indic ? 1u : 0u) << word;
  }
}

namespace {

// A page with each record a page can hold, except pictures: their reader is a stub here.
std::string writeFullPage(const char* name) {
  Page page;
  auto line = std::make_unique<TextBlock>(
      std::vector<std::string>{"漢", "字"}, std::vector<int16_t>{0, 20},
      std::vector<EpdFontFamily::Style>{EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, std::vector<uint8_t>{},
      std::vector<uint16_t>{}, BlockStyle(), std::vector<std::string>{"かんかんかんかん", "じ"});
  EXPECT_TRUE(line->valid());
  page.elements.push_back(std::make_unique<PageLine>(std::move(line), 1, 2));
  page.elements.push_back(std::make_unique<PageHorizontalRule>(30, 2, 3, 4));
  page.elements.push_back(std::make_unique<PageBox>(30, 40, uint8_t{0x1F}, 5, 6));
  page.addFootnote("1", "notes.xhtml#a-footnote-with-a-long-name");
  EXPECT_TRUE(page.addLink("chapter2.xhtml", 1, 2, 3, 4));
  const auto path = (testDir() / name).string();
  HalFile out;
  EXPECT_TRUE(out.open(path.c_str(), "wb"));
  EXPECT_TRUE(page.serialize(out));
  return path;
}

}  // namespace

TEST(PageRecord, AnyFailedReadFailsThePage) {
  const auto path = writeFullPage("crosspoint-page-read-error.bin");
  int reads = 0;
  for (;; ++reads) {
    HalFile in;
    ASSERT_TRUE(in.open(path.c_str(), "rb"));
    HalFileTest::readsUntilFailure = reads;
    bool lowMemory = false;
    const auto page = Page::deserialize(in, &lowMemory);
    const bool failed = HalFileTest::readsUntilFailure < 0;
    HalFileTest::readsUntilFailure = -1;
    if (!failed) {
      ASSERT_NE(page, nullptr);
      EXPECT_EQ(page->elements.size(), 3u);
      EXPECT_EQ(page->footnotes.size(), 1u);
      EXPECT_EQ(page->links.size(), 1u);
      break;
    }
    EXPECT_EQ(page, nullptr) << "read " << reads;
    EXPECT_FALSE(lowMemory) << "read " << reads;
  }
  EXPECT_GT(reads, 50);
  std::filesystem::remove(path);
}

TEST(PageRecord, NoMemoryForAFieldIsLowMemory) {
  const auto path = writeFullPage("crosspoint-page-low-memory.bin");
  int checks = 0;
  for (;; ++checks) {
    HalFile in;
    ASSERT_TRUE(in.open(path.c_str(), "rb"));
    fake::heapChecksUntilLow = checks;
    bool lowMemory = false;
    const auto page = Page::deserialize(in, &lowMemory);
    const bool refused = fake::heapChecksUntilLow < 0;
    fake::heapChecksUntilLow = -1;
    if (!refused) {
      EXPECT_NE(page, nullptr);
      break;
    }
    EXPECT_EQ(page, nullptr) << "check " << checks;
    EXPECT_TRUE(lowMemory) << "check " << checks;
  }
  // The elements, a long furigana, the line's furigana, the footnotes, a footnote's target, the links.
  EXPECT_EQ(checks, 6);
  std::filesystem::remove(path);
}

TEST(PageRecord, ReadsMoreElementsThanItReservesAtFirst) {
  Page page;
  for (int i = 0; i < 600; ++i) page.elements.push_back(std::make_unique<PageHorizontalRule>(30, 2, 3, i));
  const auto path = (testDir() / "crosspoint-page-many.bin").string();
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    ASSERT_TRUE(page.serialize(out));
  }
  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  const auto restored = Page::deserialize(in);
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->elements.size(), 600u);
  EXPECT_EQ(restored->elements.back()->yPos, 599);
  std::filesystem::remove(path);
}

// The CSS rules a chapter loads are filtered to the classes its HTML names, in either case.
TEST(HtmlClassScan, FindsClassAttributesInCapitals) {
  const ScopedTempDir dir;
  const std::string path = (dir.path() / "c.xhtml").string();
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    const std::string html = "<P CLASS=\"Bold wide\">a</P><p class=\"x\">b</p><p Class=\"bold\">c</p>";
    out.write(reinterpret_cast<const uint8_t*>(html.data()), html.size());
  }
  CssClassFilter classes;
  ASSERT_TRUE(collectHtmlClasses(path, classes));
  for (const char* name : {"bold", "wide", "x"}) EXPECT_TRUE(classes.mayContain(name)) << name;
}

namespace {

std::vector<std::string> parseHtmlToPageWords(ChapterHtmlSlimParser& parser, std::string& filepath,
                                              const std::string& html, const uint16_t width, const uint16_t height) {
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "anchors.xhtml").string();
  HalFile file;
  EXPECT_TRUE(file.open(filepath.c_str(), "wb"));
  EXPECT_EQ(file.write(html.data(), html.size()), html.size());
  file.close();

  parser.viewportWidth = width;
  parser.viewportHeight = height;
  std::vector<std::string> pageWords;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    auto& words = pageWords.emplace_back(" ");
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) words += std::string(block.wordText(i)) + " ";
    }
  };
  EXPECT_TRUE(parser.parseAndBuildPages());
  return pageWords;
}

std::optional<uint16_t> findRecordedAnchor(const ChapterHtmlSlimParser& parser, const std::string& id) {
  for (const auto& [key, page] : parser.getAnchors()) {
    if (key == id) return page;
  }
  return std::nullopt;
}

}  // namespace

TEST_F(ChapterHtmlSlimParserTest, InlineFootnoteAnchorsInMultiPageParagraphResolveToExactPage) {
  std::string body = "<p>Intro <a id=\"ref0\" href=\"#fn0\">[0]</a> ";
  for (int i = 0; i < 30; ++i) body += "word" + std::to_string(i) + " ";
  body += "<a id=\"ref1\" href=\"#fn1\">[1]</a> ";
  for (int i = 30; i < 60; ++i) body += "word" + std::to_string(i) + " ";
  body += "<a id=\"ref2\" href=\"#fn2\">[2]</a> tail.</p>";

  const auto pageWords = parseHtmlToPageWords(parser, filepath, "<html><body>" + body + "</body></html>", 160, 60);
  ASSERT_GE(pageWords.size(), 3u);
  for (int n = 0; n < 3; ++n) {
    const auto recorded = findRecordedAnchor(parser, "ref" + std::to_string(n));
    ASSERT_TRUE(recorded.has_value());
    ASSERT_LT(*recorded, pageWords.size());
    EXPECT_NE(pageWords[*recorded].find(" [" + std::to_string(n) + "] "), std::string::npos);
  }
}

TEST_F(ChapterHtmlSlimParserTest, BlockAnchorPushedToNextPageAndCarriedHeadingResolveToActualPage) {
  const std::string html =
      "<html><body>"
      "<p>Alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu</p>"
      "<h2 id=\"carried-h2\">Heading</h2>"
      "<p id=\"pushed-p\">Body one two three four five six seven eight</p>"
      "<p id=\"forced-p\" style=\"page-break-before:always\">Forced page text</p>"
      "</body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 160, 72);
  ASSERT_GE(pageWords.size(), 3u);

  const auto h2Page = findRecordedAnchor(parser, "carried-h2");
  const auto pushedPage = findRecordedAnchor(parser, "pushed-p");
  const auto forcedPage = findRecordedAnchor(parser, "forced-p");
  ASSERT_TRUE(h2Page && pushedPage && forcedPage);
  ASSERT_LT(*h2Page, pageWords.size());
  ASSERT_LT(*pushedPage, pageWords.size());
  ASSERT_LT(*forcedPage, pageWords.size());
  EXPECT_GT(*h2Page, 0u);
  EXPECT_EQ(*pushedPage, *h2Page);
  EXPECT_GT(*forcedPage, *pushedPage);
  EXPECT_NE(pageWords[*h2Page].find(" Heading "), std::string::npos);
  EXPECT_NE(pageWords[*pushedPage].find(" Body "), std::string::npos);
  EXPECT_NE(pageWords[*forcedPage].find(" Forced "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, BareBodyTocAnchorDoesNotEmitTrailingBlankPage) {
  parser.tocAnchors = {"chapter"};
  const auto pageWords =
      parseHtmlToPageWords(parser, filepath, "<html><body id=\"chapter\">Chapter text</body></html>", 160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" Chapter "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "chapter"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, InlineTocAnchorWithSiblingIdStaysOnItsContentPage) {
  parser.tocAnchors = {"target"};
  const auto pageWords = parseHtmlToPageWords(
      parser, filepath, "<html><body><p><a id=\"target\">MARK</a> chapter <a id=\"note\">note</a></p></body></html>",
      160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" MARK "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "target"), std::optional<uint16_t>(0));
  EXPECT_EQ(findRecordedAnchor(parser, "note"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, TerminalEmptyInlineTocAnchorDoesNotEmitTrailingBlankPage) {
  parser.tocAnchors = {"target"};
  const auto pageWords =
      parseHtmlToPageWords(parser, filepath, "<html><body><p>Text</p><a id=\"target\"/></body></html>", 160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" Text "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "target"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, StackedTableFallbackRetainsPerClosedCellAnchors) {
  std::string cell0;
  for (int i = 0; i < 40; ++i) cell0 += "alpha" + std::to_string(i) + " ";
  const std::string html =
      "<html><body><table><tr><td>a</td><td>b</td><td>c</td></tr>"
      "<tr><td>" +
      cell0 + "</td><td>Before <a id=\"cell2-anchor\">TARGET</a> after</td></tr></table></body></html>";
  // Unplanned 2-cell row in a narrow viewport falls back to stacked layout after both cells close.
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 60, 60);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "cell2-anchor");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" TARGET "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, InlineAnchorWithLeadingSpaceAfterBufferedWordResolvesToLinkPage) {
  std::string html = "<html><body><p>";
  for (int i = 0; i < 40; ++i) {
    html += "word" + std::to_string(i) + "<a id=\"ref" + std::to_string(i) + "\" href=\"#fn" + std::to_string(i) +
            "\"> [N" + std::to_string(i) + "]</a> ";
  }
  html += "tail1 tail2 tail3 tail4 tail5 tail6 tail7 tail8.</p></body></html>";

  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 140, 60);
  ASSERT_GE(pageWords.size(), 4u);
  int crossPageSplits = 0;
  for (int i = 0; i < 40; ++i) {
    const auto recorded = findRecordedAnchor(parser, "ref" + std::to_string(i));
    ASSERT_TRUE(recorded.has_value());
    ASSERT_LT(*recorded, pageWords.size());
    EXPECT_NE(pageWords[*recorded].find(" [N" + std::to_string(i) + "] "), std::string::npos);
    if (*recorded > 0 && pageWords[*recorded - 1].find(" word" + std::to_string(i) + " ") != std::string::npos) {
      ++crossPageSplits;
    }
  }
  EXPECT_GT(crossPageSplits, 0);
}

TEST_F(ChapterHtmlSlimParserTest, OversizedSplitWordBeforeInlineAnchorResolvesToMarkerPage) {
  const std::string html =
      "<html><body><p>"
      "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA "
      "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB "
      "<a id=\"after-split\" href=\"#fn\">[MARK]</a> "
      "follow1 follow2 follow3 follow4 follow5 follow6</p></body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 64, 36);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "after-split");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" [MARK] "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, AnchorOnDropCapParagraphResolvesToDropCapPage) {
  parser.embeddedStyle = true;
  const std::string html =
      "<html><body>"
      "<p>Before one two three four five six seven eight nine ten eleven twelve</p>"
      "<p id=\"dropcap-anchor\"><span style=\"float:left;font-size:3em\">T</span>he "
      "drop cap paragraph wraps beside the large initial letter on the next page.</p>"
      "</body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 140, 60);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "dropcap-anchor");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" he "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, EmptyBorderedTocBlockBreaksBeforeBorder) {
  parser.embeddedStyle = true;
  parser.tocAnchors = {"chapter"};
  const std::string html =
      "<html><body><p>Before</p>"
      "<div id=\"chapter\" style=\"border-top:1px solid;padding-top:4px\"></div>"
      "<p>After</p></body></html>";
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "bordered-toc.xhtml").string();
  HalFile file;
  ASSERT_TRUE(file.open(filepath.c_str(), "wb"));
  ASSERT_EQ(file.write(html.data(), html.size()), html.size());
  file.close();

  parser.viewportWidth = 160;
  parser.viewportHeight = 80;
  std::vector<bool> pageHasBorder;
  std::vector<std::string> pageWords;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    bool hasBorder = false;
    auto& words = pageWords.emplace_back(" ");
    for (const auto& element : page->elements) {
      if (element->getTag() == TAG_PageBox) hasBorder = true;
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) words += std::string(block.wordText(i)) + " ";
    }
    pageHasBorder.push_back(hasBorder);
  };
  ASSERT_TRUE(parser.parseAndBuildPages());
  ASSERT_EQ(pageWords.size(), 2u);
  EXPECT_FALSE(pageHasBorder[0]);
  EXPECT_TRUE(pageHasBorder[1]);
  EXPECT_NE(pageWords[1].find(" After "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "chapter"), std::optional<uint16_t>(1));
}

TEST_F(ChapterHtmlSlimParserTest, AnchoredTextBeforeOverflowingEmptyBorderedBlocksKeepsItsPage) {
  parser.embeddedStyle = true;
  const std::string html =
      "<html><body><p><a id=\"text-anchor\">Lead</a></p>"
      "<div style=\"border:1px solid;padding-top:20px;padding-bottom:20px\"></div>"
      "<div style=\"border:1px solid;padding-top:20px;padding-bottom:20px\"></div>"
      "<p>Tail</p></body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 160, 50);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "text-anchor");
  ASSERT_TRUE(recorded.has_value());
  EXPECT_EQ(*recorded, 0u);
  EXPECT_NE(pageWords[0].find(" Lead "), std::string::npos);
}

TEST_F(ChapterPagingTest, HeadingWeightFollowsCss) {
  makeParser(
      "body { font-weight: normal; }\n"
      ".light { font-weight: normal; }\n"
      ".bold { font-weight: 600; }\n"
      ".keep { font-weight: inherit; }\n"
      ".bad { font-weight: 0; }\n");
  open("body");
  open("h2", "light");
  text("light ");
  open("strong");
  text("strong");
  close("strong");
  close("h2");
  open("h2");
  text("default ");
  open("div");
  text("nested");
  close("div");
  open("div", "light");
  text("nestedlight");
  close("div");
  text("again");
  close("h2");
  open("h2", "bold");
  text("bold ");
  open("span", "light");
  text("span");
  close("span");
  close("h2");
  para("invalid", "bad");
  open("h3", "bad");
  text("invalidheading");
  close("h3");
  open("h3", "keep");
  text("inherited");
  close("h3");
  open("div", "bold");
  para("inbold");
  para("inlight", "light");
  close("div");
  para("body");
  close("body");
  finish();
  std::map<std::string, bool> bold;
  for (const auto& page : pageObjects) {
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) {
        bold[block.wordText(i)] = (block.wordStyle(i) & EpdFontFamily::BOLD) != 0;
      }
    }
  }
  const std::map<std::string, bool> expected = {
      {"light", false},     {"strong", true}, {"default", true},  {"nested", true},   {"nestedlight", false},
      {"again", true},      {"bold", true},   {"span", false},    {"invalid", false}, {"invalidheading", true},
      {"inherited", false}, {"inbold", true}, {"inlight", false}, {"body", false}};
  EXPECT_EQ(bold, expected);
}

namespace {

// Larger than the page write buffer, with every record type that follows the lines.
void fillLargePage(Page& page, const std::string& prefix) {
  for (int16_t line = 0; line < 60; ++line) {
    std::vector<std::string> words;
    std::vector<int16_t> positions;
    for (int16_t i = 0; i < 12; ++i) {
      words.push_back(prefix + std::to_string(line * 12 + i));
      positions.push_back(i * 40);
    }
    const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
    auto block = std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{});
    page.elements.push_back(std::make_unique<PageLine>(std::move(block), 0, line * 12));
  }
  page.addFootnote("1", (prefix + "note").c_str());
  ASSERT_TRUE(page.addLink((prefix + "link").c_str(), 1, 2, 3, 4));
}

void expectLargePage(const Page& page, const std::string& prefix) {
  ASSERT_EQ(page.elements.size(), 60u);
  for (int line = 0; line < 60; ++line) {
    const auto& block = *static_cast<const PageLine&>(*page.elements[line]).getBlock();
    ASSERT_EQ(block.wordCount(), 12);
    for (int i = 0; i < 12; ++i) EXPECT_EQ(block.wordText(i), prefix + std::to_string(line * 12 + i));
  }
  ASSERT_EQ(page.footnotes.size(), 1u);
  EXPECT_EQ(page.footnotes[0].href, prefix + "note");
  ASSERT_EQ(page.links.size(), 1u);
  EXPECT_EQ(page.links[0].href, prefix + "link");
  EXPECT_EQ(page.links[0].height, 4);
}

}  // namespace

TEST(PageSerialization, ConsecutiveLargePagesKeepTheirFileOffsets) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "pages.bin";
  size_t secondPage = 0;
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    Page first, second;
    fillLargePage(first, "first");
    fillLargePage(second, "second");
    ASSERT_TRUE(first.serialize(file));
    // Section stores this position in its page table right after each page.
    secondPage = file.position();
    ASSERT_GT(secondPage, 2 * 4096u);
    ASSERT_TRUE(second.serialize(file));
  }
  HalFile file;
  ASSERT_TRUE(file.open(path.c_str(), "rb"));
  ASSERT_TRUE(file.seek(secondPage));
  const auto second = Page::deserialize(file);
  ASSERT_NE(second, nullptr);
  expectLargePage(*second, "second");
  ASSERT_TRUE(file.seek(0));
  const auto first = Page::deserialize(file);
  ASSERT_NE(first, nullptr);
  expectLargePage(*first, "first");
}

TEST(PageSerialization, ReportsAFailedWrite) {
  const ScopedTempDir tempDir;
  Page page;
  fillLargePage(page, "word");
  HalFile file;
  ASSERT_TRUE(file.open((tempDir.path() / "short.bin").c_str(), "wb"));
  HalFileTest::failNextWrite = true;
  EXPECT_FALSE(page.serialize(file));
  HalFileTest::reset();
}

// An empty page fits in the write buffer, so its only write is the last flush.
TEST(PageSerialization, ReportsALastWriteThatStopsPartway) {
  const ScopedTempDir tempDir;
  const Page page;
  HalFile file;
  ASSERT_TRUE(file.open((tempDir.path() / "short.bin").c_str(), "wb"));
  HalFileTest::nextWriteTakes = 1;
  EXPECT_FALSE(page.serialize(file));
  HalFileTest::reset();
  EXPECT_TRUE(page.serialize(file));
}

TEST(PageSerialization, RejectsATruncatedPage) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "truncated.bin";
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    Page page;
    page.addFootnote("1", "note");
    ASSERT_TRUE(page.serialize(file));
  }
  std::filesystem::resize_file(path, std::filesystem::file_size(path) - 10);
  HalFile file;
  ASSERT_TRUE(file.open(path.c_str(), "rb"));
  // The link count is missing and the footnote is cut short.
  EXPECT_EQ(Page::deserialize(file), nullptr);
}
