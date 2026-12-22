#include "LineWordBoxes.h"

#include <Epub/Page.h>
#include <GfxRenderer.h>

#include <algorithm>

#include "ClippingText.h"
#include "components/themes/BaseTheme.h"

LineWordBoxes::LineWordBoxes(const GfxRenderer& renderer, const PageLine& line, const int fontId, const int left,
                             const int top, const bool hideRuby)
    : renderer(renderer),
      block(*line.getBlock()),
      line(block.linePlacement(renderer, fontId, left + line.xPos, top + line.yPos, hideRuby)) {}

int LineWordBoxes::width(const uint16_t i) const {
  return block.wordWidth(renderer, block.wordPlacement(renderer, line, i), i);
}

Rect LineWordBoxes::box(const uint16_t i, const int wordWidth) const {
  const auto at = block.wordPlacement(renderer, line, i);
  int width = wordWidth;
  if (i + 1 < block.wordCount() && block.wordXpos(i + 1) > block.wordXpos(i)) {
    width = std::min(width, static_cast<int>(block.wordXpos(i + 1) - block.wordXpos(i)));
  }
  const int top = std::min(at.y, at.top);
  const int bottom =
      std::max(at.y + renderer.getLineHeight(line.fontId), at.top + renderer.getLineHeightScaled(at.fontId, at.scale));
  return Rect{at.x, top, width, bottom - top};
}

Rect LineWordBoxes::textBox(const uint16_t i, const int wordWidth) const {
  Rect rect = box(i, wordWidth);
  if (!clippingText::hasEmSpacePrefix(block.wordText(i))) return rect;
  const auto at = block.wordPlacement(renderer, line, i);
  const int8_t spacing = block.getBlockStyle().letterSpacing;
  const int indent = at.scale == TextBlock::WORD_SCALE_ONE
                         ? renderer.getTextAdvanceX(at.fontId, "\xe2\x80\x83", block.wordStyle(i), spacing)
                         : renderer.getTextWidthScaled(at.fontId, "\xe2\x80\x83", at.scale, block.wordStyle(i),
                                                       BidiUtils::BidiBaseDir::AUTO, spacing);
  rect.x += indent;
  rect.width -= indent;
  return rect;
}

void LineWordBoxes::draw(const uint16_t i, const bool black) const {
  block.drawWord(renderer, line, block.wordPlacement(renderer, line, i), i, black);
}
