#include "NextChapterBuild.h"

#include <Arduino.h>
#include <Epub.h>
#include <Epub/ChapterSource.h>
#include <Epub/ReaderRenderSpec.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <Logging.h>

#include "ReaderGlyphWarm.h"
#include "RenderYield.h"

int NextChapterBuild::builtPageCount(const Job& job, const int spine) const {
  if (job.vertical) {
    VerticalSection built(job.epub, spine, renderer);
    return built.loadSectionFile(job.spec()) ? built.pageCount : -1;
  }
  // A partial file counts as unbuilt: its page count is only a watermark.
  Section built(job.epub, spine, renderer);
  return built.loadSectionFile(job.spec()) && !built.isPartial() ? built.pageCount : -1;
}

NextChapterBuild::Result NextChapterBuild::build(const Job& job, const int spine, const RenderYield& yield) const {
  if (job.vertical) {
    VerticalSection next(job.epub, spine, renderer);
    next.setBuildCancelHook(&yield, &RenderYield::shouldStop);
    if (next.createSectionFile(job.spec())) {
      return Result::Built;
    }
    // A cancelled vertical build persists nothing: the next attempt starts clean.
    return next.lastBuildCancelled() ? Result::Cancelled : Result::Failed;
  }
  // The horizontal build is incremental: lay it out in short slices and check for input between
  // them. On a cancel the Section's destructor keeps the pages laid out so far as a partial file,
  // so the work is not lost (see Section::suspendBuild).
  constexpr uint32_t SLICE_MS = 50;
  const ReaderRenderSpec spec = job.spec();
  Section next(job.epub, spine, renderer);
  // Load an existing partial into THIS instance before building over it: suspendBuild() keeps the
  // larger of the old partial and the new pages only when it knows the partial is there, so a
  // cancelled retry never shrinks the persisted watermark.
  next.loadSectionFile(spec);
  if (!next.startBuild(spec)) return Result::Failed;
  while (!next.isBuildComplete()) {
    if (yield.shouldStop()) return Result::Cancelled;
    if (!next.buildSomeMore(0, SLICE_MS)) return Result::Failed;
  }
  return Result::Built;
}

void NextChapterBuild::run(const Job& job, RenderYield& yield, ReaderGlyphWarm& glyphWarm) {
  // Fire over the last few pages, and on short chapters (image-only illustration chapters are
  // one page each -- with a penultimate-page-only trigger a run of them showed the Indexing popup
  // on every page turn). The window must be wide enough for SEVERAL attempts, not one: the heap
  // gate below rejects on transient fragmentation (observed: maxAlloc 69620 on one turn, 114676 two
  // turns later), so a single-attempt window loses the chapter to that sampling noise and the
  // transition pays a multi-second foreground build. Only the first attempt to pass does any work.
  constexpr int WINDOW_PAGES = 5;
  if (job.pageCount < 1 || job.page < job.pageCount - WINDOW_PAGES) return;
  if (failures >= MAX_FAILURES) return;

  // A skip or cancel below set a backoff: retrying every tick releases the font caches each time
  // (cold glyphs on the next turn), and a reader paging through a chapter's closing pages would
  // restart the build on every turn so it never reaches the end. One attempt per window is plenty.
  if (backoffUntilMs != 0 && millis() < backoffUntilMs) return;

  // The first unbuilt chapter ahead, looking past one already-built one-page chapter: a full-page
  // illustration is read in a second, too briefly for the build after it to run there, so the
  // chapter behind it has to be built from here.
  int next = job.spine + 1;
  for (int ahead = 0;; ahead++) {
    if (next < 0 || next >= job.epub->getSpineItemsCount()) return;
    const int built = builtPageCount(job, next);
    if (built < 0) break;
    if (ahead > 0 || built > 1) return;
    next++;
  }

  // Do NOT add a heap pre-gate above the release below. Free heap while reading sits near the
  // vertical floor (~95K) and the release is worth ~40-50K, so any pre-release check rejects
  // attempts that would have passed. Skipping a release costs ~250ms; the foreground build a missed
  // index causes costs 5-13s. The build runs at the worst heap moment -- right after a page render,
  // with the glyph slab warm and the current chapter resident -- so it gets the font memory first.
  // This is why the call runs BEFORE the idle glyph warm: the release empties the mini-font cache.
  glyphWarm.releaseAll();

  // Post-release gate. Vertical (the most memory-hungry build in the reader): if the largest
  // block is STILL small the build runs degraded -- observed at maxAlloc=63476: styled blocks
  // skipped, glyphs dropped, the section stamped stale the moment it was written. Leave it unbuilt:
  // a roomier tick retries, and the foreground open (which frees more first) builds it properly.
#ifdef BOARD_HAS_PSRAM
  // The build's large buffers go to PSRAM here: builds measured clean from 62 KB up. After a
  // long chapter the largest block sits near 69 KB, so a higher gate left the next chapter to
  // the foreground build.
  constexpr uint32_t VERTICAL_MIN_ALLOC = 64 * 1024;
#else
  constexpr uint32_t VERTICAL_MIN_ALLOC = 96 * 1024;
#endif
  constexpr uint32_t BACKOFF_MS = 1500;  // well under WINDOW * a turn (~600 ms)
  // Horizontal: below this the build would inflate in the lent framebuffer, leaving it white under
  // the page this tail has just drawn. The foreground build on arrival lends safely instead.
  // Less will do when the chapter is unpacked already.
  constexpr uint32_t UNPACKED_MIN_ALLOC = 48 * 1024;
  const auto horizontalMinAlloc = [&] {
    return Section(job.epub, next, renderer).hasHtmlCache() ? UNPACKED_MIN_ALLOC : chapter_source::INFLATE_HEAP_NEEDED;
  };
  const uint32_t minAlloc = job.vertical ? VERTICAL_MIN_ALLOC : horizontalMinAlloc();
  if (ESP.getMaxAllocHeap() < minAlloc) {
    LOG_DBG("ERS", "Silent index skipped, heap too tight (maxAlloc=%u)", ESP.getMaxAllocHeap());
    backoffUntilMs = millis() + BACKOFF_MS;
    return;
  }
  backoffUntilMs = 0;

  LOG_DBG("ERS", "Silently indexing chapter %d (%s, maxAlloc=%u)", next, job.vertical ? "vertical" : "horizontal",
          ESP.getMaxAllocHeap());
  // The build owns the render task for as long as it runs -- up to 18 s on a 282-page vertical
  // chapter, measured. Like every other tail task it yields the task back on a button press; the
  // foreground build that then runs early-renders, so the reader sees the page in seconds.
  yield.watchFromNow();
  switch (build(job, next, yield)) {
    case Result::Built:
      break;
    case Result::Cancelled:
      LOG_DBG("ERS", "Silent index of chapter %d cancelled by input", next);
      backoffUntilMs = millis() + BACKOFF_MS;
      break;
    case Result::Failed:
      LOG_ERR("ERS", "Failed silent indexing for chapter: %d", next);
      failures++;
      backoffUntilMs = millis() + BACKOFF_MS;
      break;
  }
}
