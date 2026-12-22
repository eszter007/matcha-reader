#include <DictTestFiles.h>
#include <Epub/VerticalParsedText.h>
#include <Epub/blocks/ImageBlock.h>
#include <HalStorage.h>
#include <SentenceMining/SentenceMiningCsv.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "JapaneseLookup.h"
#include "LookupTail.h"
#include "WordSelectionScan.h"
#include "test/ScopedTempDir.h"

// Page.cpp refers to pictures; the test pages have none.
void ImageBlock::render(GfxRenderer&, int, int) {}
bool ImageBlock::serialize(HalFile&) { return false; }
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

}  // namespace
