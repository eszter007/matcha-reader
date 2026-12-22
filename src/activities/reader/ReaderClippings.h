#pragma once

#include <I18nKeys.h>

#include <cstddef>
#include <cstdint>
#include <string>

class GfxRenderer;
class Page;
class PageLine;
struct ClippingResult;
struct Rect;
struct VerticalPage;

// The page that clippings are matched with, and where its text is drawn.
struct ClippingPage {
  uint16_t spineIndex = 0;
  uint16_t page = 0;
  uint16_t pageCount = 0;  // 0 while the chapter is laid out: clippings that only have page numbers wait
  uint32_t layoutSignature = 0;
  int fontId = 0;
  int marginTop = 0;
  int marginLeft = 0;
};

// Where a selection was started, kept until the reader confirms it.
struct ClippingSource {
  uint16_t spineIndex = 0;
  uint16_t pageNumber = 0;
  uint16_t pageCount = 0;
  uint32_t layoutSignature = 0;
  std::string bookTitle;
  std::string author;
  std::string chapterTitle;
};

// The rect of word `i` of a horizontal line, without a leading em space or the gap to the next word.
Rect clippingWordRect(const GfxRenderer& renderer, int fontId, const PageLine& line, uint16_t i, int top, int left,
                      int wordWidth);

// The open book's clippings as the EPUB reader shows them: highlights, the selection in progress on
// a vertical page, and the message after a change. The records themselves are in ClippingStore.
// A vertical page leaves out a clipping until its text offsets are checked (SavedVerticalTextCheck): before that it
// can lie on other text.
// Takes no lock itself: the caller holds the render lock for removeAt(), the draw calls, and
// indexAt() on a vertical page. The page snapshot contains highlights, so the caller drops it
// before removeAt() and save().
class ReaderClippings {
 public:
  explicit ReaderClippings(GfxRenderer& renderer) : renderer(renderer) {}

  // Index in ClippingStore of the clipping at a screen point, or -1.
  int indexAt(const Page& page, const ClippingPage& at, int x, int y) const;
  int indexAt(const VerticalPage& page, const ClippingPage& at, int x, int y) const;

  // Drawn before the page's text. The horizontal form returns whether it drew anything.
  bool drawHighlights(const Page& page, const ClippingPage& at) const;
  // The vertical form returns which cells it highlighted, 0 for none, as highlightedCells() does without drawing.
  // The selection in progress is not counted.
  uint32_t drawHighlights(const VerticalPage& page, const ClippingPage& at) const;
  uint32_t highlightedCells(const VerticalPage& page, const ClippingPage& at) const;
  // Whether a clipping without text offsets lies on the page, by its page numbers.
  static bool hasPageNumberClipping(const ClippingPage& at);

  // Both show a message with the outcome.
  void removeAt(int index);
  void save(const ClippingSource& source, const ClippingResult& selection, uint16_t paragraphIndex);

  // ClipSelectionActivity::setLiveSelection() callback; ctx is a ReaderClippings. The text range
  // [start, end) is drawn like a saved clipping; (UINT32_MAX, 0) clears it.
  static void setLiveSelection(void* ctx, uint32_t start, uint32_t end);
  bool hasLiveSelection() const { return liveStart != UINT32_MAX; }

  void showMessage(StrId text);
  // True once, when a message has been up for durationMs: the page needs a redraw without it.
  bool expireMessage(unsigned long durationMs);
  bool messageVisible() const { return messageShown; }
  StrId messageText() const { return message; }

 private:
  uint32_t matchCells(const VerticalPage& page, const ClippingPage& at, bool draw) const;

  GfxRenderer& renderer;
  uint32_t liveStart = UINT32_MAX;
  uint32_t liveEnd = 0;
  bool messageShown = false;
  StrId message = StrId::STR_CLIPPING_SAVED;
  unsigned long messageTime = 0UL;
};
