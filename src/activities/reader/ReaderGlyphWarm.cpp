#include "ReaderGlyphWarm.h"

#include <Arduino.h>
#include <Epub/Page.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <Logging.h>

#include <algorithm>
#include <numeric>
#include <string>

namespace {
// Below this largest-contiguous-block, the render path first reclaims font memory. Chosen above the
// word-lookup self-heal floor (28K) so the reader hands off a coalesced heap BEFORE the dictionary
// activity opens on top of it.
constexpr uint32_t RESUME_HEAP_FLOOR = 40 * 1024;
// Largest-block floor below which load() gives up. Also the point at which reclaiming font memory
// becomes worth its rebuild cost: below this, every page falls back to 40-70 individual on-demand SD
// glyph loads.
constexpr uint32_t LOAD_MIN_ALLOC = 12 * 1024;
constexpr uint32_t LOAD_MIN_ALLOC_BUILD = 20 * 1024;

// One bit per font style on the page.
uint8_t stylesOn(const VerticalPage& page) {
  return std::accumulate(page.glyphs.begin(), page.glyphs.end(), uint8_t{0}, [](const uint8_t m, const auto& g) {
    return static_cast<uint8_t>(m | (1u << (g.style & 0x03)));
  });
}
}  // namespace

void ReaderGlyphWarm::releaseAll() {
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  forgetPages();
}

void ReaderGlyphWarm::releaseRenderMemory() {
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseRenderMemory();
  forgetPages();
}

void ReaderGlyphWarm::releaseIfHeapLow() {
  // Low-heap floor for the resume-into-book path. A sleep wake reboots straight into the reader
  // (lastSleepFromReader) and renders on whatever fragmented heap the boot produced -- unlike
  // opening from home, which the reporter confirms is always clean. On the X3 the wider 528px
  // viewport packs more glyphs per page (bigger prewarm + font slab) than the X4's 480px, so a
  // marginal render that survives on X4 (device log: maxAlloc bottoms at ~16-34K here) OOMs
  // partway on X3: missing glyph chunks, then the dictionary can't claim its caches on top of
  // the resident font buffers ("no matches"), then home titles fail -- all cleared by going
  // home, which frees the reader. Reclaiming the font decompressor's hot-group + glyph slab
  // now coalesces the heap before the render/prewarm and the following word lookup, matching
  // what the cache-MISS build path already does. Gated so normal reading (maxAlloc 34K+ in the
  // log) is untouched; fonts reload lazily on the next prewarm.
  const auto* fcm = renderer.getFontCacheManager();
  if (!fcm) return;
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  // Release only on evidence that the heap is inadequate, not merely low: a render that served
  // every glyph proves this level works, and releasing anyway hands the next render a cold font
  // cache (kern classes, mini kern, advance table, glyph groups: ~400ms). Vertical reading sits at
  // maxAlloc 12-32K, where a bare floor test is true almost always. forceReleaseCheck keeps the
  // unconditional release for the first render after opening the book -- the resume path the floor
  // exists for, where a fragmented boot heap otherwise loses glyph chunks mid-render.
  //
  // ...or once the heap has decayed past the point where the bulk load can run. maxAlloc decays
  // monotonically while reading and never recovers on its own; this release is the only thing that
  // coalesces it. Below the load floor every page costs ~40 on-demand SD glyph loads (~300ms)
  // instead of one bulk load (~90-150ms), so one rebuild buys many warm turns. Do not widen this back
  // to a bare 40K floor: that fires on nearly every turn for no gain.
  bool starvedSinceLastRender = forceReleaseCheck;
  if (const auto* fd = fcm->getDecompressor()) {
    const uint32_t starvedNow = fd->getStarvedGlyphCount();
    starvedSinceLastRender = starvedSinceLastRender || starvedNow != starvedGlyphs;
    starvedGlyphs = starvedNow;
  }
  forceReleaseCheck = false;
  const bool cannotLoad = maxAlloc < LOAD_MIN_ALLOC;
  if (maxAlloc < RESUME_HEAP_FLOOR && (starvedSinceLastRender || cannotLoad)) {
    LOG_INF("ERS", "Low heap before render (maxAlloc=%u < %u); releasing font memory", maxAlloc, RESUME_HEAP_FLOOR);
    releaseAll();
    LOG_INF("ERS", "After font release: maxAlloc=%u", ESP.getMaxAllocHeap());
  }
}

void ReaderGlyphWarm::forgetPages() {
  verticalPage = -1;
  horizontalPage = -1;
}

void ReaderGlyphWarm::openedHorizontal() {
  idleOffset = 0;
  horizontalPage = -1;
}

void ReaderGlyphWarm::openedVertical() {
  verticalPage = -1;
  lastSeenVertical = -1;  // its first page is a new page
}

bool ReaderGlyphWarm::load(const VerticalPage& page, const int fontId) {
  // Bulk-load every glyph this page needs before drawing any of them. Otherwise each uncached
  // codepoint falls through to the on-demand path -- for an SD font, a file open plus two seeks and
  // two reads per miss into an 8-slot ring -- which for a page of hundreds of distinct kanji means
  // hundreds of SD round-trips, and 1.5-2s of render time.
  //
  // Three constraints, each one a page-blanking bug if broken:
  //
  //   clearCache() first is REQUIRED. FontDecompressor::prewarmCache() claims one of only
  //   MAX_PAGE_SLOTS page-buffer slots per call and never self-evicts ("the caller must call
  //   freePageBuffer/clearCache to reset", FontDecompressor.h). Without it every page turn claims
  //   another slot until all are stuck and no glyph resolves.
  //
  //   styleMask must list only the styles PRESENT on this page. FontCacheManager::prewarmCache()
  //   claims a slot per requested style plus one per style for the family's fallback font -- a
  //   blanket "all 4" asks for up to 8 slots, the whole MAX_PAGE_SLOTS pool, and leaves none for
  //   any other font on the page.
  //
  //   The heap floor differs by caller. The page-text string and slot claims are bare allocations,
  //   and this also runs mid-build, where an OOM aborts under -fno-exceptions. Keep 20K there: at
  //   14K the load's footprint coincided with a dense ruby page's layout dip and the build
  //   dropped glyphs (needed 11736, 9716 free), staling the cache. Rendering a build-phase page
  //   on-demand costs ~2s once per book; content integrity outranks that. Reading uses the lower
  //   floor -- there is no layout left to starve, and the fallback is worse for the heap as well
  //   as the clock (40-74 on-demand loads per page at ~7ms each, against maxAlloc that sits at
  //   12-32K, so a 20K floor rejects every load).
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm || ESP.getMaxAllocHeap() < (buildPaused ? LOAD_MIN_ALLOC_BUILD : LOAD_MIN_ALLOC)) return false;
  // clearCache() empties the mini-font cache, which holds one page per style.
  verticalPage = -1;
  fcm->clearCache();
  uint8_t styleMask = stylesOn(page);
  if (styleMask == 0) styleMask = 1 << EpdFontFamily::REGULAR;
  // Each style gets only its own glyphs: a two-glyph bold heading loaded with the whole page text
  // costs as much as the body (a 136-glyph page took 40 KB with the heading, 16 KB without).
  for (uint8_t style = 0; style < 4; style++) {
    if (!(styleMask & (1u << style))) continue;
    const std::string styleText = PageTextExtractor::fromVerticalPage(page, style);
    fcm->prewarmCache(fontId, styleText.c_str(), static_cast<uint8_t>(1u << style), /*accumulate=*/false);
  }
  return true;
}

bool ReaderGlyphWarm::warm(const VerticalPage& page, const int index, const int fontId) {
  if (!load(page, fontId)) return false;
  verticalPage = index;
  return true;
}

bool ReaderGlyphWarm::fitsBesideBuild(const VerticalPage& page) {
  // Without PSRAM the glyphs sit on top of the paused layout's working set: about 20 KB per font
  // style on the page (glyph buffers plus the kern tables they load). When that would leave less than
  // MARGIN free, load the glyphs on demand instead (~25 ms each from SD).
  if (HalMemory::hasPsram()) return true;
  // Each style present loads its kern tables plus its own glyphs.
  constexpr uint32_t COST_PER_STYLE = 4 * 1024;
  constexpr uint32_t COST_PER_GLYPH = 128;
  // Freed again when load() returns: the codepoint list, SD read buffers and kern tables of
  // the style being loaded. Measured ~15 KB above the settled cost on a two-style kanji page.
  constexpr uint32_t TRANSIENT = 12 * 1024;
  constexpr uint32_t MARGIN = 16 * 1024;
  // A style's glyph buffer is one block of up to ~14 KB, so a fragmented heap fails it too.
  constexpr uint32_t MIN_BLOCK = 16 * 1024;
  const uint32_t cost = std::max(1, __builtin_popcount(stylesOn(page))) * COST_PER_STYLE +
                        static_cast<uint32_t>(page.glyphs.size()) * COST_PER_GLYPH;
  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  const bool fits = freeHeap >= cost + TRANSIENT + MARGIN && maxAlloc >= MIN_BLOCK;
  LOG_DBG("ERS", "Early page: free=%u maxAlloc=%u, prewarm needs ~%u: %s", freeHeap, maxAlloc, cost,
          fits ? "prewarm" : "glyphs on demand");
  return fits;
}

bool ReaderGlyphWarm::verticalPageChanged() {
  const bool changed = drawnVertical != lastSeenVertical;
  lastSeenVertical = drawnVertical;
  return changed;
}

void ReaderGlyphWarm::warmNeighbour(const Section& chapter, const int page, const int fontId, const int marginTop,
                                    const int marginLeft, const bool skipRuby) {
  // Warming loads an extra page transiently, so take the classic cold turn when the largest
  // free block is tight.
  constexpr uint32_t MIN_ALLOC = 32 * 1024;
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm || ESP.getMaxAllocHeap() < MIN_ALLOC || page < 0 || page >= chapter.pageCount) return;
  const auto neighbour = chapter.loadPageAt(page);
  if (!neighbour) return;
  // createPrewarmScope() clears the cache in its constructor, freeing the MAX_PAGE_SLOTS
  // page-buffer slots, so for SD and built-in fonts each warm REPLACES the previous page's
  // glyphs even though release() keeps the result. A TTF font keeps its glyphs across scopes. The scan pass draws
  // nothing (GfxRenderer skips drawing while scanning), so the displayed framebuffer is
  // untouched and this is safe inside an async refresh window.
  auto scope = fcm->createPrewarmScope();
  neighbour->render(renderer, fontId, marginLeft, marginTop, skipRuby);
  scope.endScanAndPrewarm();
  scope.release();  // keep the warm resident for the upcoming turn
  horizontalPage = page;
}

void ReaderGlyphWarm::warmNeighbour(const VerticalSection& chapter, const int page, const int fontId) {
  if (page < 0 || page >= chapter.pageCount) return;
  verticalPage = -1;
  if (const VerticalPage* neighbour = chapter.getPage(page); neighbour && !neighbour->isImagePage()) {
    warm(*neighbour, page, fontId);
  }
}

void ReaderGlyphWarm::stepIdle(Section& chapter, const int spine, const int fontId, const bool skipRuby,
                               const unsigned long lastRenderMs, const CallRef<bool>& inputWaiting) {
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm) return;
  if (idleSpine != spine || idlePage != chapter.currentPage) {
    // Look ahead in the direction the reader last moved; page 0 (e.g. a chapter jump) reads forward.
    idleBackward =
        chapter.currentPage > 0 && (spine < idleSpine || (spine == idleSpine && chapter.currentPage < idlePage));
    idleSpine = spine;
    idlePage = chapter.currentPage;
    idleOffset = 0;
  }
  const int maxLookahead = fcm->getIdleLookaheadPages(fontId);
  const unsigned long debounceMs = maxLookahead > 1 ? 0UL : 400UL;
  const int step = idleOffset + 1;
  const int targetPage = idleBackward ? chapter.currentPage - step : chapter.currentPage + step;
  // A non-accumulating scope clears the cache, which would discard the post-render warm of the
  // target page and leave the next turn drawing every glyph cold.
  if (maxLookahead == 1 && horizontalWarm(targetPage)) idleOffset = maxLookahead;
  if (idleOffset >= maxLookahead || millis() - lastRenderMs <= debounceMs || inputWaiting()) return;
  const auto page =
      targetPage >= 0 && targetPage < static_cast<int>(chapter.pageCount) ? chapter.loadPage(targetPage) : nullptr;
  if (!page) {
    idleOffset = maxLookahead;
    return;
  }
  const auto t0 = millis();
  // Laying out a page is work, not idle time: keep the clock up for it (upstream #4469).
  HalPowerManager::Lock powerLock;
  // Accumulating only for a multi-page lookahead; one SD page keeps the warm-and-clear scope.
  auto scope = fcm->createPrewarmScope(maxLookahead > 1);
  // fontId MUST be the font the page is drawn with: render() recomputes and stores each line's word
  // x-positions, so scanning with a different font rewrites the page's layout. skipRuby as the real
  // render uses it: with furigana off the annotation glyphs are never drawn, so scanning them spends SD
  // reads and cache RAM on nothing.
  page->render(renderer, fontId, 0, 0, skipRuby);  // scan only, no pixels
  if (scope.endScanAndPrewarm()) {
    LOG_DBG("ERS", "Idle prewarm: page %d in %lums", targetPage, millis() - t0);
    ++idleOffset;
  } else {
    idleOffset = maxLookahead;  // the cache is full: stop until the next page turn
  }
}
