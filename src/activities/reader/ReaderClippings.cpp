#include "ReaderClippings.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <Epub/Page.h>
#include <Epub/RubyText.h>
#include <GfxRenderer.h>
#include <Logging.h>

#include <algorithm>

#include "ClippingStore.h"
#include "VerticalClipCells.h"
#include "activities/ActivityResult.h"
#include "clippings/ClippingText.h"
#include "clippings/ClippingWordFont.h"
#include "clippings/ClippingsManager.h"
#include "components/themes/BaseTheme.h"

namespace {
size_t countInChapter(const uint16_t spineIndex) {
  size_t count = 0;
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    if (CLIPPINGS.clippingAt(i)->spineIndex == spineIndex) ++count;
  }
  return count;
}

struct VerticalClipMatch {
  const ClippingPage& at;
  uint16_t cellIndex = 0;
  // hit test
  int x = -1;
  int y = -1;
  int hit = -1;
  // highlight pass
  const GfxRenderer* renderer = nullptr;
  size_t highlighted = 0;
  uint32_t cells = 0;
  uint32_t liveStart = UINT32_MAX;  // a clip selection in progress, drawn like a saved clipping
  uint32_t liveEnd = 0;
};

int clippingIndexForCell(const VerticalClipMatch& m, const uint16_t cellIndex, const VerticalClipCell& cell) {
  // During the layout (no page count yet) only text around the last character shows that it is in a clipping. In a
  // finished chapter it ends the chapter.
  const uint32_t end = cell.endUnknown && m.at.pageCount == 0 ? cell.startOffset : cell.endOffset;
  for (size_t j = 0; j < CLIPPINGS.clippingCount(); ++j) {
    const Clipping& clipping = *CLIPPINGS.clippingAt(j);
    if (!clipping.offsetsChecked && clipping.startOffset != UINT32_MAX) continue;
    if (clippingContainsWord(clipping, m.at.spineIndex, m.at.page, m.at.pageCount, m.at.layoutSignature, cellIndex,
                             cell.startOffset, end))
      return static_cast<int>(j);
  }
  return -1;
}
}  // namespace

Rect clippingWordRect(const GfxRenderer& renderer, const int fontId, const PageLine& line, const uint16_t i,
                      const int top, const int left, const int wordWidth) {
  const auto& block = line.getBlock();
  const char* text = block->wordText(i);
  const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
  const int skipX = clippingText::hasEmSpacePrefix(text)
                        ? clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), "\xe2\x80\x83", style)
                        : 0;
  int width = wordWidth - skipX;
  if (i + 1 < block->wordCount() && block->wordXpos(i + 1) > block->wordXpos(i)) {
    width = std::min(width, static_cast<int>(block->wordXpos(i + 1) - block->wordXpos(i) - skipX));
  }
  return Rect{left + line.xPos + block->wordXpos(i) + skipX,
              top + line.yPos +
                  block->getRubyShift(renderer.getFontAscenderSize(fontId), ruby::horizontalScale(renderer, fontId)),
              width, renderer.getLineHeight(fontId)};
}

int ReaderClippings::indexAt(const Page& page, const ClippingPage& at, const int x, const int y) const {
  const int fontId = at.fontId;
  uint16_t wordIndex = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      const int width = clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), block->laidOutWord(i), style);
      if (width <= 0) continue;
      const uint16_t index = wordIndex++;
      const Rect rect = clippingWordRect(renderer, fontId, line, i, at.marginTop, at.marginLeft, width);
      if (x < rect.x || x >= rect.x + rect.width || y < rect.y || y >= rect.y + rect.height) continue;
      const auto range = block->wordSourceRange(i);
      for (size_t j = 0; j < CLIPPINGS.clippingCount(); ++j) {
        if (clippingContainsWord(*CLIPPINGS.clippingAt(j), at.spineIndex, at.page, at.pageCount, at.layoutSignature,
                                 index, range.start, range.end))
          return static_cast<int>(j);
      }
    }
  }
  return -1;
}

int ReaderClippings::indexAt(const VerticalPage& page, const ClippingPage& at, const int x, const int y) const {
  VerticalClipMatch m{at};
  m.x = x;
  m.y = y;
  forEachVerticalClipCell(
      renderer, page, at.fontId, at.marginLeft, at.marginTop, &m, [](void* ctx, const VerticalClipCell& cell) {
        auto& m = *static_cast<VerticalClipMatch*>(ctx);
        const uint16_t index = m.cellIndex++;
        if (m.x < cell.x || m.x >= cell.x + cell.width || m.y < cell.y || m.y >= cell.y + cell.height) return true;
        m.hit = clippingIndexForCell(m, index, cell);
        return m.hit < 0;
      });
  return m.hit;
}

bool ReaderClippings::drawHighlights(const Page& page, const ClippingPage& at) const {
  const size_t chapterClippings = countInChapter(at.spineIndex);
  if (!chapterClippings) return false;

  const auto started = millis();
  size_t highlightedWords = 0;
  const int fontId = at.fontId;
  const auto isHighlighted = [&](const uint16_t wordIndex, const TextBlock::SourceRange range) {
    // ponytail: scan at most 256 C3 / 1024 S3 clippings per word; index by chapter if this becomes slow.
    for (size_t index = 0; index < CLIPPINGS.clippingCount(); ++index) {
      const Clipping& clipping = *CLIPPINGS.clippingAt(index);
      if (clippingContainsWord(clipping, at.spineIndex, at.page, at.pageCount, at.layoutSignature, wordIndex,
                               range.start, range.end))
        return true;
    }
    return false;
  };

  const auto fillHighlight = [&](const int x, const int y, const int width, const int height) {
    if (BoardConfig::isEegoA4() && renderer.getRenderMode() != GfxRenderer::BW) {
      // Gray planes start at zero and use set bits for ink, opposite to B/W.
      // MSB plane only: light gray.
      if (renderer.getRenderMode() != GfxRenderer::GRAYSCALE_MSB) return;
      for (int py = y + (y & 1); py < y + height; py += 2) {
        for (int px = x + (x & 1); px < x + width; px += 2) renderer.drawPixel(px, py, false);
      }
    } else {
      renderer.fillRectDither(x, y, width, height, Color::LightGray);
    }
  };

  uint16_t pageWordIndex = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    bool hasPreviousHighlight = false;
    int previousHighlightX = 0;
    int previousHighlightWidth = 0;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      int width = clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), block->laidOutWord(i), style);
      if (width <= 0) continue;
      const uint16_t wordIndex = pageWordIndex++;
      if (!isHighlighted(wordIndex, block->wordSourceRange(i))) {
        hasPreviousHighlight = false;
        continue;
      }

      const Rect rect = clippingWordRect(renderer, fontId, line, i, at.marginTop, at.marginLeft, width);
      const int x = rect.x;
      const int y = rect.y;
      width = rect.width;
      if (width > 0) {
        const int highlightRight = x + width;
        const int previousHighlightRight = previousHighlightX + previousHighlightWidth;
        if (hasPreviousHighlight && previousHighlightRight < x) {
          fillHighlight(previousHighlightRight, y, x - previousHighlightRight, renderer.getLineHeight(fontId));
        } else if (hasPreviousHighlight && highlightRight < previousHighlightX) {
          fillHighlight(highlightRight, y, previousHighlightX - highlightRight, renderer.getLineHeight(fontId));
        }
        fillHighlight(x, y, width, renderer.getLineHeight(fontId));
        previousHighlightX = x;
        previousHighlightWidth = width;
        hasPreviousHighlight = true;
        ++highlightedWords;
      } else {
        hasPreviousHighlight = false;
      }
    }
  }
  LOG_DBG("CLIP", "Highlight pass: chapter_clips=%u highlighted_words=%u time=%lums",
          static_cast<unsigned>(chapterClippings), static_cast<unsigned>(highlightedWords), millis() - started);
  return highlightedWords != 0;
}

bool ReaderClippings::hasPageNumberClipping(const ClippingPage& at) {
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    const Clipping& clipping = *CLIPPINGS.clippingAt(i);
    if (clipping.spineIndex == at.spineIndex && clipping.startOffset == UINT32_MAX &&
        clippingStoredRangeMatchesLayout(clipping, at.pageCount, at.layoutSignature) && at.page >= clipping.startPage &&
        at.page <= clipping.endPage) {
      return true;
    }
  }
  return false;
}

uint32_t ReaderClippings::drawHighlights(const VerticalPage& page, const ClippingPage& at) const {
  return matchCells(page, at, /*draw=*/true);
}

uint32_t ReaderClippings::highlightedCells(const VerticalPage& page, const ClippingPage& at) const {
  return matchCells(page, at, /*draw=*/false);
}

uint32_t ReaderClippings::matchCells(const VerticalPage& page, const ClippingPage& at, const bool draw) const {
  const size_t chapterClippings = countInChapter(at.spineIndex);
  if (!chapterClippings && !(draw && hasLiveSelection())) return 0;

  const auto started = millis();
  VerticalClipMatch m{at};
  m.renderer = draw ? &renderer : nullptr;
  m.liveStart = liveStart;
  m.liveEnd = liveEnd;
  forEachVerticalClipCell(renderer, page, at.fontId, at.marginLeft, at.marginTop, &m,
                          [](void* ctx, const VerticalClipCell& cell) {
                            auto& m = *static_cast<VerticalClipMatch*>(ctx);
                            const uint16_t index = m.cellIndex++;
                            const bool inClipping = clippingIndexForCell(m, index, cell) >= 0;
                            if (inClipping) m.cells = m.cells * 31 + index + 1;
                            const bool inSelection = cell.startOffset < m.liveEnd && m.liveStart < cell.endOffset;
                            if (m.renderer && (inClipping || inSelection)) {
                              m.renderer->fillRectDither(cell.x, cell.y, cell.width, cell.height, Color::LightGray);
                              m.highlighted++;
                            }
                            return true;
                          });
  if (draw) {
    LOG_DBG("CLIP", "Vertical highlight pass: chapter_clips=%u cells=%u time=%lums",
            static_cast<unsigned>(chapterClippings), static_cast<unsigned>(m.highlighted), millis() - started);
  }
  return m.cells;
}

void ReaderClippings::removeAt(const int index) {
  const bool removed = CLIPPINGS.removeClippingAt(static_cast<size_t>(index));
  if (!removed) LOG_ERR("CLIP", "Failed to delete highlighted clipping %d", index);
  showMessage(removed ? StrId::STR_CLIPPING_REMOVED : StrId::STR_CLIPPING_DELETE_FAILED);
}

void ReaderClippings::save(const ClippingSource& source, const ClippingResult& selection,
                           const uint16_t paragraphIndex) {
  const uint16_t startPage = static_cast<uint16_t>(source.pageNumber + selection.startPageOffset);
  const uint16_t endPage = static_cast<uint16_t>(source.pageNumber + selection.endPageOffset);
  const auto addResult =
      CLIPPINGS.addClipping(source.spineIndex, startPage, endPage, source.pageCount, selection.startWordIndex,
                            selection.endWordIndex, selection.wordCount, source.chapterTitle.c_str(), paragraphIndex,
                            selection.text, source.layoutSignature, selection.startOffset, selection.endOffset);
  bool exported = false;
  if (addResult == ClippingStore::AddResult::Added) {
    exported = ClippingsManager::saveClipping(source.bookTitle, source.author, source.chapterTitle, startPage + 1,
                                              selection.text);
  }
  showMessage(addResult == ClippingStore::AddResult::LimitReached ? StrId::STR_CLIPPING_LIMIT_REACHED
              : exported                                          ? StrId::STR_CLIPPING_SAVED
              : addResult == ClippingStore::AddResult::Added      ? StrId::STR_CLIPPING_EXPORT_FAILED
                                                                  : StrId::STR_CLIPPING_FAILED);
}

void ReaderClippings::setLiveSelection(void* ctx, const uint32_t start, const uint32_t end) {
  auto* clippings = static_cast<ReaderClippings*>(ctx);
  clippings->liveStart = start;
  clippings->liveEnd = end;
}

void ReaderClippings::showMessage(const StrId text) {
  message = text;
  messageShown = true;
  messageTime = millis();
}

bool ReaderClippings::expireMessage(const unsigned long durationMs) {
  if (!messageShown || millis() - messageTime < durationMs) return false;
  messageShown = false;
  return true;
}
