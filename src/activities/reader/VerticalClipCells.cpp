#include "VerticalClipCells.h"

#include <GfxRenderer.h>
#include <Kinsoku.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

uint32_t countCodepoints(const std::string& text) {
  return static_cast<uint32_t>(
      std::count_if(text.begin(), text.end(), [](const char c) { return (static_cast<uint8_t>(c) & 0xC0) != 0x80; }));
}

}  // namespace

bool VerticalCellOffsets::cellText(const size_t i, uint32_t& codepoints) const {
  const VerticalGlyph& g = page_.glyphs[i];
  if (VerticalParsedText::isImageMarker(g.codepoint)) return false;
  codepoints = 1;
  if (g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun) {
    const std::string& text = page_.glyphTextStr(g);
    if (text.empty()) return false;
    codepoints = countCodepoints(text);
  } else if (g.codepoint == 0) {
    return false;
  }
  return true;
}

bool VerticalCellOffsets::next(const size_t i, uint32_t& start, uint32_t& codepoints) {
  if (!cellText(i, codepoints)) return false;
  start = textOffsetNear(page_.glyphs[i].textOffsetLow, offset_);
  // A gaiji's replacement takes no offset: its cells end where the next one starts. After the page's last
  // cell, the next page's start ends the cell. A run is not cut there: its text can continue on the next page.
  const VerticalGlyph& g = page_.glyphs[i];
  const bool run = g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun;
  uint32_t nextStart = run ? UINT32_MAX : page_.nextPageTextOffset;
  endUnknown_ = !run && nextStart == UINT32_MAX;
  for (size_t j = i + 1; j < page_.glyphs.size(); j++) {
    uint32_t ignored = 0;
    if (!cellText(j, ignored)) continue;
    nextStart = textOffsetNear(page_.glyphs[j].textOffsetLow, start);
    endUnknown_ = false;
    break;
  }
  if (nextStart >= start) codepoints = std::min(codepoints, nextStart - start);
  offset_ = start + codepoints;
  return true;
}

void verticalColumnXs(const VerticalPage& page, std::vector<int>& columnX) {
  // Punctuation and small kana are drawn shifted inside their cell, so their glyph x is not the
  // column's. Anchor every cell to the leftmost upright glyph of its column (or the leftmost glyph
  // when a column has none), so a selection reads as one straight column.
  columnX.assign(page.columnCount, -1);
  std::vector<bool> columnUpright(page.columnCount, false);
  for (const VerticalGlyph& g : page.glyphs) {
    if (g.column >= columnX.size() || VerticalParsedText::isImageMarker(g.codepoint)) continue;
    if (g.renderKind == VerticalGlyph::ListMarker) continue;
    const bool upright = g.renderKind == VerticalGlyph::Upright;
    if (upright && !columnUpright[g.column]) {
      columnUpright[g.column] = true;
      columnX[g.column] = g.x;
    } else if (columnX[g.column] < 0 || (upright == columnUpright[g.column] && g.x < columnX[g.column])) {
      columnX[g.column] = g.x;
    }
  }
}

int verticalCellTop(const VerticalPage& page, const size_t glyphIndex, const int cellPx) {
  // A glyph's y is where its ink is drawn. For a full-size upright glyph that is the cell top; a
  // small kana is centred in its frame (JLREQ A.11) and 。、 sit at the cell's head, so their y is
  // off the row, and a cell taken from it overlaps its neighbour. Columns do not share one row
  // grid (a half-width bracket shifts everything after it), so the cell top comes from the
  // nearest full-size neighbour in the same column: one cell above the next, or one cell below
  // the previous.
  const auto shifted = [](const VerticalGlyph& g) {
    if (g.renderKind != VerticalGlyph::Upright) return false;
    const int shiftType = Kinsoku::verticalShiftType(g.codepoint);
    return Kinsoku::isSmallKana(g.codepoint) || shiftType == 1 || shiftType == 5;
  };
  const auto isFullUpright = [&](const VerticalGlyph& g) {
    return g.renderKind == VerticalGlyph::Upright && !VerticalParsedText::isImageMarker(g.codepoint) && !shifted(g);
  };
  const VerticalGlyph& g = page.glyphs[glyphIndex];
  if (!shifted(g)) return g.y;
  for (size_t j = glyphIndex + 1; j < page.glyphs.size() && page.glyphs[j].column == g.column; j++) {
    if (isFullUpright(page.glyphs[j])) return static_cast<int>(page.glyphs[j].y) - glyphCellPx(g, cellPx);
  }
  for (size_t j = glyphIndex; j-- > 0 && page.glyphs[j].column == g.column;) {
    if (isFullUpright(page.glyphs[j])) return static_cast<int>(page.glyphs[j].y) + glyphCellPx(page.glyphs[j], cellPx);
  }
  return g.y;
}

void forEachVerticalClipCell(const GfxRenderer& renderer, const VerticalPage& page, const int fontId,
                             const int marginLeft, const int marginTop, void* ctx, const VerticalClipCellVisitor visit,
                             const int knownCellPx) {
  const int cellPx = knownCellPx > 0 ? knownCellPx : verticalCellPx(renderer, fontId);
  std::vector<int> columnX;
  verticalColumnXs(page, columnX);
  VerticalCellOffsets offsets(page);
  uint32_t previousParagraph = UINT32_MAX;
  // Cells are handed over one behind, so a cell can be stretched down to the next one in its
  // column: a selection then reads as one unbroken bar per column, across the air that
  // punctuation shifts and kinsoku spacing leave between glyphs.
  VerticalClipCell pending;
  bool hasPending = false;
  const auto emit = [&](const VerticalClipCell* next) {
    if (!hasPending) return true;
    if (next && next->column == pending.column && next->y > pending.y) {
      pending.height = static_cast<int16_t>(std::max<int>(pending.height, next->y - pending.y));
    }
    hasPending = false;
    return visit(ctx, pending);
  };
  for (size_t i = 0; i < page.glyphs.size(); i++) {
    const VerticalGlyph& g = page.glyphs[i];
    uint32_t start = 0;
    uint32_t codepoints = 0;
    if (!offsets.next(i, start, codepoints)) continue;
    const int glyphCell = glyphCellPx(g, cellPx);
    int height = glyphCell;
    if (g.renderKind == VerticalGlyph::RotatedRun) {
      const std::string& text = page.glyphTextStr(g);
      const int advance = renderer.getTextAdvanceX(fontId, text.c_str(), static_cast<EpdFontFamily::Style>(g.style));
      height = std::max(glyphCell, glyphCell == cellPx ? advance : advance * glyphCell / std::max(1, cellPx));
    }
    VerticalClipCell cell;
    const int x = g.column < columnX.size() && columnX[g.column] >= 0 ? columnX[g.column] : g.x;
    cell.x = static_cast<int16_t>(x + marginLeft);
    cell.y = static_cast<int16_t>(verticalCellTop(page, i, cellPx) + marginTop);
    cell.width = static_cast<int16_t>(glyphCell);
    cell.height = static_cast<int16_t>(height);
    cell.column = g.column;
    cell.row = g.row;
    cell.glyphIndex = static_cast<uint16_t>(std::min<size_t>(i, UINT16_MAX));
    cell.startOffset = start;
    cell.endOffset = start + codepoints;
    cell.endUnknown = offsets.endUnknown();
    cell.paragraphStart = previousParagraph != UINT32_MAX && g.paragraphIndex != previousParagraph;
    previousParagraph = g.paragraphIndex;
    if (!emit(&cell)) return;
    pending = cell;
    hasPending = true;
  }
  emit(nullptr);
}

void forEachVerticalLinkSpan(const GfxRenderer& renderer, const VerticalPage& page, const int fontId,
                             const int marginLeft, const int marginTop, void* ctx,
                             const VerticalLinkSpanVisitor visit) {
  if (page.links.empty()) return;
  struct State {
    const VerticalPage& page;
    void* ctx = nullptr;
    VerticalLinkSpanVisitor visit = nullptr;
    VerticalLinkSpan span;
    uint16_t column = 0;
    void emit() {
      if (span.link) visit(ctx, span);
      span.link = nullptr;
    }
  } state{page, ctx, visit, {}};
  forEachVerticalClipCell(
      renderer, page, fontId, marginLeft, marginTop, &state, [](void* ctx, const VerticalClipCell& cell) {
        State& s = *static_cast<State*>(ctx);
        const uint8_t id = s.page.glyphs[cell.glyphIndex].linkId;
        if (s.span.link && (s.span.link->id != id || s.column != cell.column)) s.emit();
        if (id == 0) return true;
        if (!s.span.link) {
          const auto& links = s.page.links;
          const auto link =
              std::find_if(links.begin(), links.end(), [id](const VerticalPageLink& l) { return l.id == id; });
          if (link == links.end()) return true;
          s.span = {&*link, cell.x, cell.y, cell.width, cell.height};
          s.column = cell.column;
          return true;
        }
        s.span.x = std::min(s.span.x, cell.x);
        s.span.width = std::max(s.span.width, cell.width);
        s.span.height = static_cast<int16_t>(cell.y + cell.height - s.span.y);
        return true;
      });
  state.emit();
}
