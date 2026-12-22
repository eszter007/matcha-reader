#pragma once

#include <Epub/VerticalParsedText.h>

#include <cstddef>
#include <cstdint>
#include <vector>

class GfxRenderer;

// One selectable unit of a vertical page for clippings: a character cell, or a whole rotated or
// upright Latin run. Offsets are chapter-visible codepoint offsets, the same coordinate the
// horizontal TextBlock source ranges use, so a clipping made in either layout highlights in both.
struct VerticalClipCell {
  int16_t x = 0;  // screen rect, margins applied
  int16_t y = 0;
  int16_t width = 0;
  int16_t height = 0;
  uint16_t column = 0;
  uint16_t row = 0;
  uint16_t glyphIndex = 0;
  uint32_t startOffset = 0;  // [start, end)
  uint32_t endOffset = 0;
  bool paragraphStart = false;
  // The page's last character, read before the next page's start is known. It can be a gaiji's replacement,
  // whose text range is empty.
  bool endUnknown = false;
};

// Where a glyph's cell is, margins not applied. Small kana and half-em punctuation are drawn
// shifted inside their cell, so their own x/y is not the cell's: a column's x is its leftmost
// upright glyph's, and a shifted glyph's top comes from a full-size neighbour in its column.
void verticalColumnXs(const VerticalPage& page, std::vector<int>& columnX);
int verticalCellTop(const VerticalPage& page, size_t glyphIndex, int cellPx);

// The text offsets of a page's cells, glyph by glyph in reading order.
class VerticalCellOffsets {
 public:
  explicit VerticalCellOffsets(const VerticalPage& page) : page_(page), offset_(page.visibleTextOffset) {}
  // The cell of glyph i, the glyphs taken in order. False for a glyph with no cell: an inline image or an
  // empty run. A run's cell holds its codepoints, up to where the next cell or page starts.
  bool next(size_t i, uint32_t& start, uint32_t& codepoints);
  // VerticalClipCell::endUnknown of the cell next() returned last.
  bool endUnknown() const { return endUnknown_; }

 private:
  bool cellText(size_t i, uint32_t& codepoints) const;
  const VerticalPage& page_;
  uint32_t offset_;
  bool endUnknown_ = false;
};

// Visits every text cell of `page` in reading order. The visitor returns false to stop early.
// Each glyph carries the low bits of its own offset; text without a cell (spaces, ruby) lies between
// two cells.
using VerticalClipCellVisitor = bool (*)(void* ctx, const VerticalClipCell& cell);
// cellPx > 0 gives the cell size, measured where the reader font is loaded: measured after it is
// released, the reference glyph reports the line height and every cell comes out too narrow.
void forEachVerticalClipCell(const GfxRenderer& renderer, const VerticalPage& page, int fontId, int marginLeft,
                             int marginTop, void* ctx, VerticalClipCellVisitor visit, int cellPx = 0);

// Visits the part of each link in each column of `page`: the rect around its characters.
struct VerticalLinkSpan {
  const VerticalPageLink* link = nullptr;
  int16_t x = 0;  // screen rect, margins applied
  int16_t y = 0;
  int16_t width = 0;
  int16_t height = 0;
};
using VerticalLinkSpanVisitor = void (*)(void* ctx, const VerticalLinkSpan& span);
void forEachVerticalLinkSpan(const GfxRenderer& renderer, const VerticalPage& page, int fontId, int marginLeft,
                             int marginTop, void* ctx, VerticalLinkSpanVisitor visit);
