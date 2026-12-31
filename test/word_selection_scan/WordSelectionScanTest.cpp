#include <DictTestFiles.h>
#include <Epub/VerticalParsedText.h>
#include <Epub/blocks/ImageBlock.h>
#include <HalStorage.h>
#include <SentenceMining/SentenceMiningCsv.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "JapaneseLookup.h"
#include "LookupTail.h"
#include "WordSelectionScan.h"
#include "test/ScopedTempDir.h"

// Page.cpp refers to pictures; the test pages have none.
void ImageBlock::render(GfxRenderer&, int, int) {}
bool ImageBlock::serialize(serialization::BufferedFileWriter&) { return false; }
std::unique_ptr<ImageBlock> ImageBlock::deserialize(HalFile&, bool*) { return nullptr; }

namespace {

constexpr uint8_t NOUN = DictIndexRecord::POS_OTHER;

class WordSelectionScanTest : public ::testing::Test {
 protected:
  void SetUp() override {
    testRoot() = dir.path().string();
    DictIndex::releaseCaches();
  }
  void TearDown() override { DictIndex::releaseCaches(); }

  // The words the scan offers on `text`, separated by spaces.
  static std::string words(WordSelectionScan& scan) {
    while (!scan.step(UINT32_MAX)) {
    }
    std::string out;
    for (size_t i = 0; i < scan.selectToAllIdx.size(); i++) {
      if (!out.empty()) out += ' ';
      for (size_t k = 0; k < scan.selectableGlyphs[i].matchLen; k++) {
        WordSelectionScan::encodeUtf8(scan.allGlyphs[scan.selectToAllIdx[i] + k].codepoint, out);
      }
    }
    return out;
  }
  static std::string wordsOf(const std::string& text) {
    WordSelectionScan scan;
    scan.initFromUtf8Text(text);
    return words(scan);
  }

  ScopedTempDir dir;
};

// One column: `before`, the marks "!?" set upright in one cell, then `after`.
VerticalPage pageWithMarks(const std::u32string& before, const std::u32string& after) {
  VerticalPage page;
  page.columnCount = 1;
  const auto add = [&page](const uint32_t cp) {
    VerticalGlyph g;
    g.codepoint = cp;
    g.row = static_cast<uint8_t>(page.glyphs.size());
    g.y = static_cast<uint16_t>(page.glyphs.size() * 20);
    page.glyphs.push_back(g);
  };
  for (const char32_t cp : before) add(cp);
  add(0);
  page.glyphs.back().renderKind = VerticalGlyph::UprightRun;
  page.glyphs.back().textId = page.internText("!?");
  for (const char32_t cp : after) add(cp);
  return page;
}

std::string pageText(const WordSelectionScan& scan) {
  std::string text;
  for (const auto& g : scan.allGlyphs) WordSelectionScan::encodeUtf8(g.codepoint, text);
  return text;
}

TEST_F(WordSelectionScanTest, UprightMarksAreText) {
  buildDictionary(dir.path(), {{"受験", 200, NOUN, "exam"}, {"本", 200, NOUN, "book"}});
  WordSelectionScan scan;
  scan.initFromVerticalPage(pageWithMarks(U"受験", U"本"), 20);
  EXPECT_EQ(pageText(scan), "受験!?本");
  EXPECT_EQ(scan.allGlyphs[2].row, scan.allGlyphs[3].row);
  EXPECT_EQ(words(scan), "受験 本");
  EXPECT_EQ(sentencemining::sentenceHtml("", "受験", pageText(scan).substr(6)), "<b>受験</b>!?");
}

TEST_F(WordSelectionScanTest, UprightMarksOnTheNextPageAreText) {
  std::string lookup;
  std::string mining;
  lookuptail::append(pageWithMarks(U"験", U"本"), lookup, &mining);
  EXPECT_EQ(lookup, "験!?本");
  EXPECT_EQ(mining, "験!?本");
}

TEST(LookupTailTest, ASentenceGoesOnOnTheNextPage) {
  const auto join = [](const char* word, std::string after, const char* next, const bool midWord) {
    lookuptail::appendNextPage(next, midWord, word, after);
    return after;
  };
  EXPECT_EQ(join("a", " big", "house", false), " big house");
  EXPECT_EQ(join("a", " inter", "national", true), " international");
  EXPECT_EQ(join("big", "", "house", false), " house");
  EXPECT_EQ(join("inter", "", "national", true), "national");
  EXPECT_EQ(join("猫", "", "house", false), "house");
  EXPECT_EQ(join("猫", "が", "いる", false), "がいる");
}

// Sideways words go into a saved sentence, but are no lookup text.
TEST_F(WordSelectionScanTest, ASentenceKeepsItsSidewaysWords) {
  const auto page = [](const std::vector<std::pair<std::string, int>>& cells) {
    VerticalPage out;
    out.columnCount = 1;
    for (const auto& [text, paragraph] : cells) {
      VerticalGlyph g;
      g.paragraphIndex = paragraph;
      g.row = static_cast<uint8_t>(out.glyphs.size());
      g.y = static_cast<uint16_t>(out.glyphs.size() * 20);
      if (static_cast<unsigned char>(text[0]) < 0x80) {
        g.codepoint = 0;
        g.renderKind = VerticalGlyph::RotatedRun;
        g.textId = out.internText(text);
      } else {
        size_t at = 0;
        g.codepoint = utf8DecodeAt(text, at);
      }
      out.glyphs.push_back(g);
    }
    return out;
  };
  WordSelectionScan scan;
  scan.initFromVerticalPage(
      page(
          {{"OLD", 0}, {"MY", 1}, {"犬", 1}, {"HELLO", 1}, {"WORLD", 1}, {"猫", 1}, {"END", 1}, {"NEW", 2}, {"本", 2}}),
      20);
  EXPECT_EQ(pageText(scan), "犬猫本");
  const auto text = [&scan](const size_t from, const size_t to, const uint32_t paragraph, const bool atEnds) {
    std::string out;
    scan.appendPageText(from, to, paragraph, atEnds, out);
    return out;
  };
  EXPECT_EQ(text(0, 1, 1, true), "MY犬HELLO WORLD");
  EXPECT_EQ(text(1, 2, 1, false), "猫");
  EXPECT_EQ(text(2, 2, 1, true), "END");
  EXPECT_EQ(text(0, 2, 1, false), "犬HELLO WORLD猫");

  std::string lookup, mining, idle;
  EXPECT_EQ(lookuptail::append(page({{"SAY", 3}, {"犬", 3}, {"HI", 3}, {"猫", 3}, {"本", 4}}), lookup, &mining), 3u);
  EXPECT_EQ(lookup, "犬猫");
  EXPECT_EQ(mining, "SAY犬HI猫");
  lookuptail::append(page({{"SAY", 3}, {"犬", 3}, {"HI", 3}, {"猫", 3}, {"本", 4}}), idle, nullptr);
  EXPECT_EQ(idle, lookup);
}

// こと before the marks is no longer a match than こと itself, which opens the grammar page.
TEST_F(WordSelectionScanTest, MarksDoNotLengthenAGrammarMatch) {
  buildDictionary(dir.path(), {{"こと", 200, NOUN, "thing"}});
  buildDictionary(dir.path(), {{"こと", 200, 0, "nominalizer"}}, "grammar");
  WordSelectionScan scan;
  scan.initFromVerticalPage(pageWithMarks(U"こと", U"本"), 20);
  int length = 2;
  std::string headword;
  std::string definition;
  japanese_lookup::grammarAround(scan, 0, nullptr, length, headword, definition, "TEST");
  EXPECT_EQ(length, 2);
  EXPECT_EQ(headword, "");
}

// After digits the counter is the word, as the lookup shows it, whatever longer word the dictionary has.
TEST_F(WordSelectionScanTest, ACounterEndsTheWordAfterDigits) {
  buildDictionary(dir.path(), {{"日", 200, NOUN, "[counter] day"},
                               {"日中", 220, NOUN, "daytime"},
                               {"中", 200, NOUN, "middle"},
                               {"目", 200, NOUN, "eye"}});
  buildDictionary(dir.path(), {{"日後", 100, NOUN, "Hino"}}, "names");
  EXPECT_EQ(wordsOf("1日中"), "1日 中");
  EXPECT_EQ(wordsOf("5日後"), "5日");
  EXPECT_EQ(wordsOf("3日目"), "3日目");
  EXPECT_EQ(wordsOf("日中"), "日中");
}

TEST_F(WordSelectionScanTest, AKanjiNumberTakesItsCounterUnlessTheDictionaryHasTheWord) {
  buildDictionary(dir.path(), {{"八", 200, NOUN, "eight"}, {"歳", 200, NOUN, "years"}, {"十分", 200, NOUN, "enough"}});
  EXPECT_EQ(wordsOf("八歳"), "八歳");
  EXPECT_EQ(wordsOf("十分"), "十分");
}

}  // namespace
