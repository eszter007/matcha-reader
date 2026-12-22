#pragma once

#include <Epub/Page.h>
#include <Epub/VerticalParsedText.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

// One line at (5, 100): "one" at x 0, "two" at 30, "six" at 60, each 24 px wide.
// fonts: a TextBlock font slot per word. ruby: a reading per word.
inline Page horizontalPage(const std::vector<int32_t>& fonts = {}, std::vector<std::string> ruby = {}) {
  std::vector<TextBlock::SourceRange> ranges(3);
  for (uint32_t i = 0; i < 3; i++) {
    ranges[i].start = i * 4;
    ranges[i].end = i * 4 + 3;
  }
  const std::vector<EpdFontFamily::Style> styles(3, EpdFontFamily::REGULAR);
  auto block = std::make_unique<TextBlock>(
      std::vector<std::string>{"one", "two", "six"}, std::vector<int16_t>{0, 30, 60}, styles, std::vector<uint8_t>{},
      std::vector<uint16_t>{}, BlockStyle(), std::move(ruby), fonts, std::vector<TextBlock::LinkSpan>{}, ranges);
  Page page;
  page.elements.push_back(std::make_unique<PageLine>(std::move(block), 5, 100));
  return page;
}

// One column at x 200: four 8 px cells from y 0, text offsets 50 to 53.
inline VerticalPage verticalPage() {
  VerticalPage page;
  page.visibleTextOffset = 50;
  page.columnCount = 1;
  for (uint16_t i = 0; i < 4; i++) {
    VerticalGlyph glyph;
    glyph.codepoint = 0x6F22;  // 漢
    glyph.x = 200;
    glyph.y = static_cast<uint16_t>(i * 8);
    glyph.row = static_cast<uint8_t>(i);
    glyph.textOffsetLow = 50u + i;
    page.glyphs.push_back(glyph);
  }
  return page;
}
