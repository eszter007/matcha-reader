#pragma once

#include <Epub/Page.h>
#include <Epub/blocks/VerticalTextBlock.h>
#include <GfxRenderer.h>

#include "CrossPointSettings.h"

namespace ReaderPageRender {

// Draws a page as the reader shows it: its content, then the reading guidelines when they are on.
__attribute__((noinline)) inline void draw(GfxRenderer& renderer, const Page& page, const int fontId, const int x,
                                           const int y, const bool skipRuby) {
  page.render(renderer, fontId, x, y, skipRuby);
  if (!SETTINGS.readingGuidelinesEnabled) return;
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int bodyWidth = renderer.getScreenWidth() - left - right - 2 * SETTINGS.screenMargin;
  page.renderGuidelines(renderer, fontId, x, y, bodyWidth, skipRuby);
}

// The same for a page of vertical text. Ruby is in the body font: its SUP style draws at 50%, so furigana is half
// the body size at every font size (JLREQ 3.3.2), matching the half-em ruby gap the layout reserves.
__attribute__((noinline)) inline void draw(GfxRenderer& renderer, const VerticalPage& page, const int fontId,
                                           const int x, const int y, const bool skipRuby) {
  const VerticalTextBlock block(page);
  const int cellPx =
      skipRuby ? block.render(renderer, fontId, x, y, true) : block.render(renderer, fontId, fontId, x, y, true);
  if (SETTINGS.readingGuidelinesEnabled) {
    block.renderGuidelines(renderer, cellPx, x, y, SETTINGS.getCharacterSpacing());
  }
}

}  // namespace ReaderPageRender
