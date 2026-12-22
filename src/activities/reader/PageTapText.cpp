#include "PageTapText.h"

#include <Epub/Page.h>
#include <GfxRenderer.h>

#include <algorithm>

#include "VerticalClipCells.h"
#include "clippings/ClippingText.h"
#include "clippings/LineWordBoxes.h"
#include "components/themes/BaseTheme.h"

void PageTapText::record(const GfxRenderer& renderer, const Page& page, const int fontId, const int marginTop,
                         const int marginLeft, const bool hideRuby) {
  portENTER_CRITICAL(&mux);
  valid = false;
  portEXIT_CRITICAL(&mux);

  uint8_t count = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    int first = -1;
    int last = -1;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      if (!clippingText::hasVisibleText(block->wordText(i))) continue;
      if (first < 0) first = i;
      last = i;
    }
    if (first < 0) continue;
    if (count == MAX_LINES) return;  // stays invalid
    const LineWordBoxes boxes(renderer, line, fontId, marginLeft, marginTop, hideRuby);
    const auto wordRect = [&](const uint16_t i) { return boxes.textBox(i, std::max(boxes.width(i), 0)); };
    const Rect a = wordRect(static_cast<uint16_t>(first));
    const Rect b = first == last ? a : wordRect(static_cast<uint16_t>(last));
    lines[count++] = {static_cast<int16_t>(a.x), static_cast<int16_t>(std::min(a.y, b.y)),
                      static_cast<int16_t>(b.x + b.width),
                      static_cast<int16_t>(std::max(a.y + a.height, b.y + b.height))};
  }
  const auto halfLine = static_cast<int16_t>(renderer.getLineHeight(fontId) / 2);
  portENTER_CRITICAL(&mux);
  lineCount = count;
  slop = halfLine;
  valid = true;
  portEXIT_CRITICAL(&mux);
}

std::optional<bool> PageTapText::hit(const int x, const int y, const int reach) const {
  std::optional<bool> found;
  portENTER_CRITICAL(&mux);
  if (valid) {
    found = false;
    for (uint8_t i = 0; i < lineCount && !*found; ++i) {
      const Line& line = lines[i];
      const int around = slop * reach;
      found = x >= line.left - around && x < line.right + around && y >= line.top - around && y < line.bottom + around;
    }
  }
  portEXIT_CRITICAL(&mux);
  return found;
}

bool textAt(const GfxRenderer& renderer, const Page& page, const int fontId, const int marginTop, const int marginLeft,
            const bool hideRuby, const int x, const int y, const int reach) {
  // A fingertip is not a stylus: the gap between two words or two lines still counts as the
  // nearer word, up to half a line out. The word-select screen then picks that nearest word.
  const int slop = renderer.getLineHeight(fontId) / 2 * reach;
  return std::any_of(page.elements.begin(), page.elements.end(), [&](const auto& element) {
    if (element->getTag() != TAG_PageLine) return false;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) return false;
    const LineWordBoxes boxes(renderer, line, fontId, marginLeft, marginTop, hideRuby);
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      if (!clippingText::hasVisibleText(block->wordText(i))) continue;
      const int width = boxes.width(i);
      if (width <= 0) continue;
      const Rect rect = boxes.textBox(i, width);
      if (x >= rect.x - slop && x < rect.x + rect.width + slop && y >= rect.y - slop &&
          y < rect.y + rect.height + slop) {
        return true;
      }
    }
    return false;
  });
}

bool textAt(const GfxRenderer& renderer, const VerticalPage& page, const int fontId, const int marginTop,
            const int marginLeft, const int x, const int y, const int reach) {
  struct Hit {
    int x;
    int y;
    int reach;
    bool found;
  } hit{x, y, reach, false};
  forEachVerticalClipCell(renderer, page, fontId, marginLeft, marginTop, &hit,
                          [](void* ctx, const VerticalClipCell& cell) {
                            auto& h = *static_cast<Hit*>(ctx);
                            // Half a cell per step of reach beyond the cell itself.
                            const int slop = (h.reach - 1) * cell.width / 2;
                            h.found = h.x >= cell.x - slop && h.x < cell.x + cell.width + slop &&
                                      h.y >= cell.y - slop && h.y < cell.y + cell.height + slop;
                            return !h.found;
                          });
  return hit.found;
}
