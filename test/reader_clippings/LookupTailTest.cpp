#include <Epub/Page.h>
#include <Epub/VerticalParsedText.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "LookupTail.h"
#include "WordSelectionScan.h"

void WordSelectionScan::encodeUtf8(const uint32_t cp, std::string& out) { utf8AppendCodepoint(cp, out); }

namespace {

constexpr int CONTEXT = WordSelectionScan::kLookupContextChars;

std::string repeated(const std::string& text, const int times) {
  std::string out;
  for (int i = 0; i < times; i++) out += text;
  return out;
}

Page pageOf(const std::vector<std::vector<std::string>>& lines) {
  Page page;
  for (const auto& words : lines) {
    const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
    const std::vector<int16_t> x(words.size(), 0);
    auto block = std::make_unique<TextBlock>(words, x, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{},
                                             BlockStyle(), std::vector<std::string>{}, std::vector<int32_t>{},
                                             std::vector<TextBlock::LinkSpan>{}, std::vector<TextBlock::SourceRange>{});
    page.elements.push_back(std::make_unique<PageLine>(std::move(block), 0, 0));
  }
  return page;
}

VerticalGlyph glyph(const uint32_t codepoint, const uint32_t paragraph = 7) {
  VerticalGlyph g;
  g.codepoint = codepoint;
  g.paragraphIndex = paragraph;
  return g;
}

TEST(LookupTailTest, OnlyAsciiWordsAreSpaced) {
  std::string lookup;
  std::string mining;
  lookuptail::append(pageOf({{"to", "the"}, {"公園", "へ", "go", "、", "on"}}), lookup, mining);
  EXPECT_EQ(mining, "to the公園へgo、on");
  EXPECT_EQ(mining.substr(0, lookup.size()), lookup);
  EXPECT_EQ(lookuptail::spacedWords(pageOf({{"to", "the"}, {"park", "."}})), "to the park .");
}

TEST(LookupTailTest, BothTextsEndAtTheirLimit) {
  std::string lookup;
  std::string mining;
  lookuptail::append(pageOf({{repeated("猫", 100), repeated("本", 100)}}), lookup, mining);
  EXPECT_EQ(lookup, repeated("猫", CONTEXT));
  EXPECT_EQ(mining, repeated("猫", 100) + repeated("本", lookuptail::MINING_CHARS - 100));
  EXPECT_EQ(lookuptail::spacedWords(pageOf({{std::string(119, 'a'), "b", "c"}})), std::string(119, 'a') + " b");
}

TEST(LookupTailTest, AVerticalTailIsOneParagraph) {
  VerticalPage page;
  page.glyphs = {glyph(U'猫'), glyph(U'が'), glyph(U'本', 8)};
  std::string lookup;
  std::string mining;
  EXPECT_EQ(lookuptail::append(page, lookup, &mining), 7u);
  EXPECT_EQ(lookup, "猫が");
  EXPECT_EQ(mining, "猫が");
}

TEST(LookupTailTest, ARunAddsNoNulToAVerticalTail) {
  VerticalPage page;
  VerticalGlyph rotated = glyph(U'x');
  rotated.renderKind = VerticalGlyph::RotatedRun;
  VerticalGlyph upright = glyph(0);
  upright.renderKind = VerticalGlyph::UprightRun;
  page.glyphs = {rotated, upright, glyph(U'猫')};
  std::string lookup;
  lookuptail::append(page, lookup, nullptr);
  EXPECT_EQ(lookup, "猫");
}

// The idle scan asks without the mining text, the panel with it.
TEST(LookupTailTest, TheScanAndThePanelGetTheSameVerticalLookupText) {
  VerticalPage page;
  for (uint32_t i = 0; i < 200; i++) page.glyphs.push_back(glyph(0x4E00 + i));
  std::string scan;
  std::string panel;
  std::string mining;
  EXPECT_EQ(lookuptail::append(page, scan, nullptr), lookuptail::append(page, panel, &mining));
  EXPECT_EQ(scan, panel);
  EXPECT_EQ(scan.size(), static_cast<size_t>(CONTEXT) * 3);
  EXPECT_EQ(mining.size(), static_cast<size_t>(lookuptail::MINING_CHARS) * 3);
}

}  // namespace
