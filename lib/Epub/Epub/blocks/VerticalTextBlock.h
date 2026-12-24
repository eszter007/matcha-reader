#pragma once

#include <utility>

#include "../VerticalParsedText.h"

class GfxRenderer;

// Renders a single VerticalPage (produced by VerticalParsedText) to the
// screen. Analogous to TextBlock::render() in the horizontal pipeline, but
// deliberately kept as a free-standing class rather than a TextBlock
// subclass -- TextBlock's exact virtual interface wasn't verified against
// this checkout, and the two layouts differ enough (per-character cells vs.
// per-line word runs) that forcing a shared base class would likely cost
// more in awkward indirection than it saves. If/when this lands upstream,
// reconciling the two under a common `Block` interface (so Page can hold
// either) is the natural follow-up cleanup once the column code is proven
// out.
class VerticalTextBlock {
 public:
  // Holds a REFERENCE, not a copy: a page is ~10KB of glyphs plus a ruby string per glyph,
  // and the old by-value constructor silently copied all of it on every single page render
  // -- observed on device as an OOM abort when a mid-build render hit the copy at a
  // low-heap moment. Every caller constructs the block on the stack and renders within the
  // page's lifetime; do not store a VerticalTextBlock beyond its page.
  explicit VerticalTextBlock(const VerticalPage& page) : page_(page) {}

  // Both return the cell size the page was drawn with, for renderGuidelines().
  int render(GfxRenderer& renderer, int fontId, int offsetX = 0, int offsetY = 0, bool black = true) const;
  int render(GfxRenderer& renderer, int fontId, int rubyFontId, int offsetX, int offsetY, bool black = true) const;

  // Draws a thin line on the left of each column of body text, over the height of the text area. Columns set
  // only in enlarged text (headings) get none. characterSpacingPx is the spacing the page was laid out with.
  void renderGuidelines(const GfxRenderer& renderer, int cellPx, int offsetX, int offsetY,
                        int characterSpacingPx) const;

  // Inline images only, at the positions render() puts them: the grayscale refine of an image on a
  // text page when its text stays B/W.
  void renderImages(GfxRenderer& renderer, int offsetX, int offsetY) const;
  bool hasImages() const;

  const VerticalPage& page() const { return page_; }

 private:
  const VerticalPage& page_;
};
