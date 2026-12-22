#pragma once

#include <Epub/blocks/TextBlock.h>

#include <cstdint>

class GfxRenderer;
class PageLine;
struct Rect;

// The words of one line of a horizontal page, where the page draws them. fontId is the reader's font,
// left and top the page's margins; hideRuby: the page is drawn without its ruby. The line and the renderer must outlive
// it.
class LineWordBoxes {
 public:
  LineWordBoxes(const GfxRenderer& renderer, const PageLine& line, int fontId, int left, int top, bool hideRuby);

  // The width word i is drawn with. A word with visible text and no width takes no place in a clipping's word index.
  int width(uint16_t i) const;
  // Word i up to the next word: as high as the line's text, higher where an enlarged word is. wordWidth is width(i).
  Rect box(uint16_t i, int wordWidth) const;
  // The same without a leading em space.
  Rect textBox(uint16_t i, int wordWidth) const;
  int fontId(uint16_t i) const { return block.wordPlacement(renderer, line, i).fontId; }
  void draw(uint16_t i, bool black) const;

 private:
  const GfxRenderer& renderer;
  const TextBlock& block;
  TextBlock::LinePlacement line;
};
