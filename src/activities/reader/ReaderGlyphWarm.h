#pragma once

#include <cstdint>

#include "CallRef.h"

class GfxRenderer;
class Section;
class VerticalSection;
struct VerticalPage;

// The glyphs of the pages around the reader, loaded ahead of a turn, and which pages are warm. A font
// cache emptied in any way leaves no page warm: a stale claim makes the next render skip its bulk load
// and fetch every glyph one at a time. Both tasks use it; the caller holds the render lock for every call.
class ReaderGlyphWarm {
 public:
  explicit ReaderGlyphWarm(GfxRenderer& renderer) : renderer(renderer) {}

  // Frees what reloads on demand. The one way the reader trades caches for heap, in either layout.
  void releaseAll();
  // Frees only what a render claims (font page slots, the glyph slab), even with plenty of total free
  // heap, keeping the SD fonts' advance tables: a build in progress measures with them, and rebuilding
  // their 16KB under build pressure fails (buildAdvanceTable OOM, dropped glyphs). For heap handed back
  // to a live build.
  void releaseRenderMemory();
  // Before a render on a low heap: releaseAll(), when the last render ran short of glyph memory or the
  // bulk load no longer fits.
  void releaseIfHeapLow();
  // The font caches were emptied elsewhere (Section::startBuild() does that).
  void forgetPages();
  // A chapter was opened: what is warm belongs to the one before it.
  void openedHorizontal();
  void openedVertical();

  bool horizontalWarm(const int page) const { return horizontalPage == page; }
  bool verticalWarm(const int page) const { return verticalPage == page; }

  // Bulk-loads a vertical page's glyphs into the SD-font mini cache. No vertical page counts as
  // warm afterwards. Returns false when the heap was too tight: nothing changed, and the page still draws
  // with its glyphs loaded on demand.
  bool load(const VerticalPage& page, int fontId);
  // load(), and `index` is the warm page if that worked.
  bool warm(const VerticalPage& page, int index, int fontId);
  void setVerticalWarm(const int page) { verticalPage = page; }
  // While a page is drawn between two steps of a vertical build, load() leaves the build more heap.
  void setBuildPaused(const bool paused) { buildPaused = paused; }
  // Whether load() fits next to a paused vertical build.
  static bool fitsBesideBuild(const VerticalPage& page);

  // The vertical page a render draws, noted before the draw: the chapter's current page can move on
  // during it (a button press in a 100-700ms render).
  void drawingVertical(const int page) { drawnVertical = page; }
  int lastDrawnVertical() const { return drawnVertical; }
  // Whether that page is another one than at the last call. The warm evicts the page on screen (the mini
  // cache holds one page), so warming again after a redraw of the same page costs two loads for nothing.
  bool verticalPageChanged();
  // The horizontal page just drawn replaced the warm one.
  void horizontalPageDrawn() { horizontalPage = -1; }

  // Warms one page of the open chapter for the next turn. Does nothing for a page it does not have.
  void warmNeighbour(const Section& chapter, int page, int fontId, int marginTop, int marginLeft, bool skipRuby);
  void warmNeighbour(const VerticalSection& chapter, int page, int fontId);

  // Between frames: warms one of the pages after the current one, in the direction the reader last
  // moved. A TTF font collects several pages; an SD-card font warms one, some time after the last render
  // to spare the SD bus. inputWaiting is asked last, so idle frames with nothing to warm skip the reads.
  void stepIdle(Section& chapter, int spine, int fontId, bool skipRuby, unsigned long lastRenderMs,
                const CallRef<bool>& inputWaiting);

 private:
  GfxRenderer& renderer;
  // The page whose glyphs sit in the font cache; -1 = none known.
  int horizontalPage = -1;
  int verticalPage = -1;
  int drawnVertical = -1;
  int lastSeenVertical = -1;
  // stepIdle(): the reader's position, and how many pages ahead of it are done.
  int idleSpine = -1;
  int idlePage = -1;
  int idleOffset = 0;
  bool idleBackward = false;
  bool buildPaused = false;
  bool forceReleaseCheck = true;  // the first render after opening the book
  uint32_t starvedGlyphs = 0;     // the font's count at the last releaseIfHeapLow()
};
