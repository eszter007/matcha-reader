// The pages of EpubReaderActivity on the screen: text, images, gray planes, highlights and the status bar.

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <Epub/Page.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/VerticalSection.h>
#include <Epub/blocks/ImageBlock.h>
#include <Epub/blocks/VerticalTextBlock.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "EpubReaderActivity.h"
#include "EpubReaderUtils.h"
#include "ReaderPageRender.h"
#include "ReaderUtils.h"
#include "SdCardFont.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/PageGlyphSnapshot.h"
#include "util/ScreenshotUtil.h"
#if CROSSPOINT_VECTOR_FONTS
#include <TtfEpdFont.h>
#endif

// The lambdas marked NO_LOCK_CHECK in this file are handed on through CallRef, where Clang cannot see that
// the lock is held. They run before the method that makes them returns.

namespace {
// Images: Black & White draws them as a dot pattern in the B/W pass, and text keeps its usual anti-aliasing. Night
// Mode does the same on panels that skip the gray pass after an inverted page: an image would keep only its B/W
// base, where both grays are black.
bool imagesDithered(const GfxRenderer& renderer) {
  return SETTINGS.imageRendering == CrossPointSettings::IMAGES_DISPLAY_BW ||
         (display.isInverted() && !renderer.grayscaleCapabilities().supported());
}

// Whether a vertical text page with images has anything for the gray pass.
bool textPageWantsGray(const GfxRenderer& renderer) { return !imagesDithered(renderer) || SETTINGS.textAntiAliasing; }

class ImageDither {
 public:
  explicit ImageDither(GfxRenderer& renderer)
      : on(imagesDithered(renderer)), renderer(renderer), before(renderer.imagesDitheredInBw()) {
    renderer.setDitherImagesInBw(on);
  }
  ~ImageDither() { renderer.setDitherImagesInBw(before); }
  ImageDither(const ImageDither&) = delete;
  ImageDither& operator=(const ImageDither&) = delete;

  const bool on;

 private:
  GfxRenderer& renderer;
  const bool before;
};
}  // namespace

// TODO: Failure handling
void EpubReaderActivity::render(RenderLock&& lock) {
  // Recorded on every exit, after any vertical build this render starts has set its flag.
  struct RelayoutTaken {
    std::atomic<uint32_t>& taken;
    uint32_t seen;
    ~RelayoutTaken() { taken.store(seen); }
  } relayoutTaken{relayoutsTaken_, relayoutsRequested_.load()};
  if (leavingReader()) return;  // nobody will see this frame
  chapterChanging.store(false, std::memory_order_release);
  verticalLoad_.renderStarted();
  // Here rather than in renderContents(), so vertical pages get the reading waveform too.
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  // Presses from here on are what the speculative tail gives way to (RenderYield::turnRequested(),
  // the image warm). Sampled at the START: a menu press made while this page was still
  // refreshing came before the tail began, and the tail then warmed the next page for seconds
  // while the menu waited (device log: 6.4s from press to menu).
  yield_.renderStarted();
  imageWarm_.renderStarted();
  // Overlay work the loop task could not do while this task held the lock.
  if (paintOwedOverlay()) return;
  // Cleared before the epub guard: a page without links must not leave the previous
  // page's rectangles tappable. A vertical page may stay on screen: renderVerticalPage() clears those.
  if (!verticalSection) pageLinks_.clearLinks();
  // The book did not open: the only thing to draw is the dialog saying why.
  if (loadFailurePopup.isActive()) {
    renderer.clearScreen();
    loadFailurePopup.processRender(renderer, mappedInput);
    return;
  }

  if (!epub) return;
  // A radio start in flight takes ~50 KB while the stack comes up: the page waits for it rather than
  // take the heap beside it (X3: abort() in a page restore at free 22,676 B). About 20 ms, once a visit.
  bleturner::settleStart();
  // Runs under the render task's RenderLock; catches every requestUpdate()
  // exit from the overlay while its deferred chrome refresh is still pending.
  settleOverlayRefresh();

  // The old page snapshot must not compete with chapter builds for heap.
  // An open overlay gets a fresh snapshot after the new page is rendered.
  discardOverlayPage();

  // edge case handling for sub-zero spine index
  if (currentSpineIndex < 0) {
    currentSpineIndex = 0;
  }
  // based bounds of book, show end of book screen
  if (currentSpineIndex > epub->getSpineItemsCount()) {
    currentSpineIndex = epub->getSpineItemsCount();
  }

  // Show end of book screen
  if (currentSpineIndex == epub->getSpineItemsCount()) {
    // Save progress at spine=spineCount so the library shows 100%.
    saveProgress(currentSpineIndex, 0, 1);
    renderEndOfBook("ERS");
    autoTurn.stop();
    showPendingSyncSaveError();
    return;
  }

  // Apply screen viewable areas and additional padding
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += SETTINGS.screenMargin;
  orientedMarginLeft += SETTINGS.screenMargin;
  orientedMarginRight += SETTINGS.screenMargin;

  orientedMarginBottom += readerBottomReserve(useVerticalText());

  const uint16_t viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;
  const uint16_t viewportHeight = renderer.getScreenHeight() - orientedMarginTop - orientedMarginBottom;
  lastViewportWidth = viewportWidth;
  lastViewportHeight = viewportHeight;
  // Capture for loop()'s lazy partial-extension start (must match this render's layout params).
  buildViewportWidth = viewportWidth;
  buildViewportHeight = viewportHeight;

  const ReaderRenderSpec renderSpec = readerSpec(viewportWidth, viewportHeight);

  const bool reflowingInPlace = reflowIfLayoutChanged(renderSpec);
  glyphWarm_.releaseIfHeapLow();

  if (useVerticalText()) {
    renderVerticalPage(viewportWidth, viewportHeight, orientedMarginLeft, orientedMarginTop, reflowingInPlace);
  } else {
    renderHorizontalPage(renderSpec, orientedMarginTop, orientedMarginLeft);
  }
}

bool EpubReaderActivity::keepEarlyPage(const bool stillBuilding) {
  if (!stillBuilding && verticalLoad_.takeDrawnPage(verticalSection->currentPage)) {
    // The build lent the framebuffer after the page was drawn and handed it back white. The panel
    // still shows the page, but a transparent sleep screen draws over the buffer: repaint it.
    earlyPage_.oweRepaintIfLent(renderer.frameBufferLoanCount());
    // Marks the page could not show before the chapter was laid out. After an input, which can be a page turn, and
    // under an open panel, stepVerticalBuild() looks for them once the page rests.
    if (yield_.turnRequested() || panel_.drawn()) {
      earlyPage_.oweMarks();
    } else if (bookmarkMarkChanged() || verticalHighlightsChanged()) {
      earlyPage_.oweRepaint();
      invalidatePageSnapshot();
    }
    // Under an open toolbar or panel the page and chrome on screen stay as they are; the status bar
    // catches up with the next page drawn.
    if (!panel_.drawn() && !repaintEarlyPageIfNeeded()) return false;
    saveProgress(currentSpineIndex, verticalSection->currentPage, verticalSection->pageCount);
    LOG_DBG("ERS", "Keeping early-rendered page %d; skipping duplicate refresh", verticalSection->currentPage);
    markPageRendered();
    showPendingSyncSaveError();
    return true;
  }
  if (stillBuilding && verticalLoad_.pageDrawn() && verticalSection->currentPage >= verticalSection->pageCount) {
    // An anchored preview showed a page the full build has not written yet. The screen already
    // shows it; drawing now would put "out of bounds" in the framebuffer.
    LOG_DBG("ERS", "Page %d not laid out yet (%u so far); keeping the early page", verticalSection->currentPage,
            verticalSection->pageCount);
    showPendingSyncSaveError();
    return true;
  }
  return false;
}

// The section stays, so a turn still reaches its other pages and the next redraw tries this one again.
void EpubReaderActivity::giveUpOnPage(const bool lowHeap) {
  LOG_ERR("ERS", "Page %d: retry limit reached (%s)", chapter()->currentPage, lowHeap ? "low heap" : "unreadable");
  forgetPageReadFailures();
  // A gray pass still due for this page would be drawn over the message.
  imagePage_.cancel();
  if (lowHeap) {
    // No status bar: its page counts and titles allocate without a check.
    glyphWarm_.releaseAll();
    if (verticalSection) verticalSection->releasePageCache();
    renderer.clearScreen();
    pageBufferStale = false;
    const int margin = SETTINGS.screenMargin;
    const Rect bounds{margin, 300, renderer.getScreenWidth() - 2 * margin, 3 * renderer.getLineHeight(UI_12_FONT_ID)};
    UITheme::drawCenteredWrappedText(renderer, bounds, UI_12_FONT_ID, tr(STR_LOW_MEMORY_RETRY), 3, true,
                                     EpdFontFamily::BOLD, UITheme::TextVerticalAlignment::TOP);
    renderer.displayBuffer();
    showPendingSyncSaveError();
  } else {
    showPageLoadError();
  }
  if (verticalSection && verticalSection->isBuilding()) {
    // The end of a build keeps the early page without a refresh, but the message now covers it.
    earlyPage_.oweRepaint();
    glyphWarm_.releaseRenderMemory();  // the build needs its headroom back, as after any page drawn during it
  }
}

bool EpubReaderActivity::keepChapterAfterFailedRead(const bool lowHeap, const bool canReadAgain) {
  autoTurn.stop();
  bool giveUp;
  if (lowHeap) {
    // A try takes milliseconds and memory can come back a moment later: a time limit, not a count.
    if (lowHeapReadSinceMs_ == 0) lowHeapReadSinceMs_ = millis();
    giveUp = millis() - lowHeapReadSinceMs_ >= LOW_HEAP_READ_RETRY_MS;
  } else {
    giveUp = ++pageLoadRetryCount > MAX_PAGE_LOAD_RETRIES;
  }
  if (giveUp) {
    giveUpOnPage(lowHeap);
    return true;
  }
  if (lowHeap) {
    // The saved pages are valid, and a rebuild would need far more memory than the read.
    LOG_ERR("ERS", "Page read refused on low heap; keeping cache and retrying");
    glyphWarm_.releaseAll();
    ImageBlock::releaseRenderCache();
  } else if (pageLoadRetryCount == 1 && canReadAgain) {
    // A card error can pass; a damaged page fails again.
    LOG_ERR("ERS", "Page read failed; reading it again");
  } else {
    return false;
  }
  // The render cleared the framebuffer for this page: until the next try draws it, nothing may be painted
  // on it, and the end of a build may not take it for the early page.
  pageBufferStale = true;
  if (verticalSection && verticalSection->isBuilding()) earlyPage_.oweRepaint();
  requestUpdate();
  showPendingSyncSaveError();
  return true;
}

void EpubReaderActivity::handleVerticalPageReadFailure() {
  glyphWarm_.setBuildPaused(false);
  if (keepChapterAfterFailedRead(verticalSection->lastReadHeapRefused(), !verticalSection->buildBroken())) return;
  LOG_ERR("ERS", "Failed to get vertical page");
  keepVerticalPage(verticalSection->currentPage);
  verticalSection->clearCache();
  dropVerticalSection();
  requestChapterReload();
  showPendingSyncSaveError();
}

EpubReaderActivity::ShownVerticalPage EpubReaderActivity::drawVerticalImagePage(const VerticalPage& vpage,
                                                                                const uint16_t viewportWidth,
                                                                                const uint16_t viewportHeight,
                                                                                const int orientedMarginLeft,
                                                                                const int orientedMarginTop) {
  const int reserve = readerBottomReserve(/*verticalMode=*/false);
  // Release ImageBlock's pixel-cache RAM slot on every exit from this function. renderContents()
  // (the horizontal path) has always had this guard; vertical never did, so any time the slot
  // DID engage here its 6x16KB stayed resident for good. Observed on device: the heap fell
  // 132KB -> 30KB across a single image page and never recovered, after which maxAlloc sat at
  // 8692 and everything downstream failed -- "Page record needs 8424 bytes, refusing read"
  // spinning every 30ms, and image re-extraction unable to obtain its 32KB inflate window.
  // Latent for as long as the slot's heap gate kept declining; a leak the moment it stopped.
  struct PxcSlotGuard {
    ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
  } pxcSlotGuard;
  const ImageDither dither(renderer);

  // NOT releasing font memory here: measured, it returns ~2.7KB (and 0 when the caches are
  // already cold), nowhere near the ~65KB the slot's gate needs, while costing a glyph and
  // kern-table reload on the next text page. The gate is cleared by not leaking, not by this.
  const auto drawImagePage = [&]() {
    // Rotated image pages hand render() the natural dims and (0, 0): it switches to the
    // adjacent orientation, fits and centres there. Disabled for one commit (0d4d1aa0) while
    // render() had no rotation support and silently drew nothing; restored with it.
    if (vpage.imageRotated) {
      ImageBlock imgBlock(vpage.imagePath, vpage.imageSrcPath, vpage.imageWidth, vpage.imageHeight);
      imgBlock.setRotated(true, static_cast<int16_t>(reserve));
      imgBlock.render(renderer, 0, 0);
    } else {
      int iw = vpage.imageWidth;
      int ih = vpage.imageHeight;
      // Shared with ReaderImageWarm so a background-warmed cache has EXACTLY the
      // dimensions this render asks for.
      ImageBlock::fitWithin(viewportWidth, viewportHeight, iw, ih);
      ImageBlock fitBlock(vpage.imagePath, vpage.imageSrcPath, static_cast<int16_t>(iw), static_cast<int16_t>(ih));
      const int imgX = orientedMarginLeft + (viewportWidth - iw) / 2;
      const int imgY = orientedMarginTop + (viewportHeight - ih) / 2;
      fitBlock.render(renderer, imgX, imgY);
    }
  };

  ReaderImagePage::Spec spec;
  spec.key = imageRefineKey(verticalSection->currentPage);
  spec.refineOnly = imagePage_.takeRequest(spec.key);
  // An image page also starts the warm of the page after it (post-render tail).
  if (!spec.refineOnly) glyphWarm_.drawingVertical(verticalSection->currentPage);
  spec.asyncBw = canShowImagePageAsync();
  const bool refreshRunning = spec.asyncBw && !spec.refineOnly;
  spec.gray.strips = renderer.supportsStripGrayscale();
  // Each strip re-reads the WHOLE pixel cache (it is row-major in image space, so a physical
  // band can't seek to its rows): 160-row strips make a 480px page 3 strips instead of 6.
  spec.gray.stripRows = 160;
  const auto drawPage = [&]() NO_LOCK_CHECK {
    drawImagePage();
    renderStatusBar();
  };
  const auto wantsGray = [&] { return !dither.on && ReaderImagePage::hasGrayTones(vpage.imagePath); };
  imagePage_.present(spec, CallRef<void>(drawPage), CallRef<void>(drawImagePage), CallRef<bool>(wantsGray),
                     {pagesUntilFullRefresh, forcedRefreshPending});
  return {.picturesShown = true, .refreshRunning = refreshRunning};
}

EpubReaderActivity::ShownVerticalPage EpubReaderActivity::drawVerticalTextPage(const VerticalPage& vpage) {
  const bool hasImages = VerticalTextBlock(vpage).hasImages();
  const ImageDither dither(renderer);
  ShownVerticalPage shown;
  ReaderImagePage::Spec spec;
  spec.key = imageRefineKey(verticalSection->currentPage);
  spec.refineOnly = hasImages && imagePage_.takeRequest(spec.key);
  if (!spec.refineOnly) glyphWarm_.drawingVertical(verticalSection->currentPage);
  const bool vGlyphsWarm = spec.refineOnly || glyphWarm_.verticalWarm(verticalSection->currentPage);
  if (hasImages) {
    // Shown like any page with images: B/W now, the grays (text too when AA is on) once the
    // reader rests on the page, so flipping through costs one refresh each.
    spec.asyncBw = canShowImagePageAsync();
    shown.refreshRunning = spec.asyncBw && !spec.refineOnly;
    spec.gray.strips = renderer.supportsStripGrayscale();
    spec.gray.stripRows = 160;
    const auto drawPage = [&]() NO_LOCK_CHECK {
      renderVerticalPageBody(vpage, vGlyphsWarm);
      renderStatusBar();
    };
    const auto drawPlanes = [&]() NO_LOCK_CHECK {
      renderVerticalPageBody(vpage, /*glyphsAlreadyWarm=*/true, /*imagesOnly=*/!SETTINGS.textAntiAliasing);
    };
    const auto wantsGray = [&] { return textPageWantsGray(renderer); };
    imagePage_.present(spec, CallRef<void>(drawPage), CallRef<void>(drawPlanes), CallRef<bool>(wantsGray),
                       {pagesUntilFullRefresh, forcedRefreshPending});
    ImageBlock::releaseRenderCache();
    shown.refineOnly = spec.refineOnly;
    if (shown.refineOnly) return shown;
    shown.picturesShown = true;
  } else if (!restorePageSnapshot()) {
    renderVerticalPageBody(vpage, vGlyphsWarm);
    savePageSnapshot();
  }
  pageSnapshotArmed_ = false;  // a panel opened from this page arms it again
  // Re-assert the claim for the page the body just prewarmed (it cleared it above).
  if (!vGlyphsWarm) glyphWarm_.setVerticalWarm(verticalSection->currentPage);
  return shown;
}

void EpubReaderActivity::showPendingSyncSaveError() {
  if (!pendingSyncSaveError) return;
  pendingSyncSaveError = false;
  GUI.drawPopup(renderer, tr(STR_SAVE_PROGRESS_FAILED));
}

void EpubReaderActivity::showPageLoadError() {
  renderer.clearScreen();
  pageBufferStale = false;
  renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
  renderStatusBar();
  renderer.displayBuffer();
  autoTurn.stop();
  showPendingSyncSaveError();
}

void EpubReaderActivity::showChapterNotice(const char* text) {
  renderer.drawCenteredText(UI_12_FONT_ID, 300, text, true, EpdFontFamily::BOLD);
  renderStatusBar();
  renderer.displayBuffer();
}

void EpubReaderActivity::renderVerticalPage(const uint16_t viewportWidth, const uint16_t viewportHeight,
                                            const int orientedMarginLeft, const int orientedMarginTop,
                                            const bool reflowingInPlace) {
  if (failedVerticalSpineIndex == currentSpineIndex) {
    // This spine index failed to build and no new try was asked for (typically a transient low-heap
    // allocation failure) -- show a real error instead of silently re-attempting the same
    // expensive (multi-second) build every render, which looks like an infinite "Indexing" hang.
    showPageLoadError();
    return;
  }

  // A build that render() left running and loop() finished between frames: the section holds the
  // finished chapter in RAM, and loadVerticalChapter() places it without a reload -- a degraded build
  // stamps its file stale for the NEXT open, and reloading it now would start the whole build over.
  const bool finishedBetweenFrames = verticalLoad_.takeFinished();
  if (!verticalSection || (finishedBetweenFrames && !verticalSection->isBuilding())) {
    if (!loadVerticalChapter(viewportWidth, viewportHeight, finishedBetweenFrames, reflowingInPlace)) return;
  }

  // While the chapter is still building, the early page's bookkeeping is the baseline mid-build
  // turns offset from: a render then (the menu opening over the page) draws normally and leaves it.
  const bool stillBuilding = verticalSection->isBuilding();
  if (keepEarlyPage(stillBuilding)) {
    if (stillBuilding) return;
    if (const auto* vpage = verticalSection->getPage()) {
      forgetPageReadFailures();
      collectVerticalPageLinks(*vpage);
      // The early render shows pictures in B/W only: their grays follow once the reader rests, as on any page.
      shownPageHasImages_ = VerticalTextBlock(*vpage).hasImages();
      if (shownPageHasImages_ && !panel_.drawn()) {
        imagePage_.queueGrays(imageRefineKey(verticalSection->currentPage), textPageWantsGray(renderer));
      }
    }
    // The page is up and the chapter complete: the idle work starts, as after any page drawn.
    lastRenderCompleteMs = millis();
    glyphWarm_.drawingVertical(verticalSection->currentPage);
    runPostRenderTail(viewportWidth, viewportHeight, /*vertical=*/true, 0, 0, /*keptEarlyPage=*/true);
    warmNextPageImageCache(viewportWidth, viewportHeight);
    pageBufferStale = renderer.frameBufferContentsStale();
    return;
  }
  pageLinks_.clearPage();
  // A page drawn between build slices (the menu over it) is the early render's situation: the
  // build's working set is resident, so the glyph prewarm keeps the build-phase floor.
  glyphWarm_.setBuildPaused(stillBuilding);

  renderer.clearScreen();
  pageBufferStale = false;

  if (verticalSection->pageCount == 0) {
    showChapterNotice(tr(STR_EMPTY_CHAPTER));
    autoTurn.stop();
    showPendingSyncSaveError();
    return;
  }

  if (verticalSection->currentPage < 0 || verticalSection->currentPage >= verticalSection->pageCount) {
    LOG_DBG("ERS", "Vertical page out of bounds: %d (max %d, building=%d)", verticalSection->currentPage,
            verticalSection->pageCount, stillBuilding);
    showChapterNotice(tr(STR_OUT_OF_BOUNDS));
    autoTurn.stop();
    showPendingSyncSaveError();
    return;
  }

  updateBookmarkFlag();

  ShownVerticalPage shown;
  {
    const auto* vpage = verticalSection->getPage();
    if (!vpage) {
      handleVerticalPageReadFailure();
      return;
    }
    forgetPageReadFailures();
    collectVerticalPageLinks(*vpage);

    // The overlay and the full-frame gray pass share the renderer's single stored-BW slot, and
    // finishPageRender() snapshots the new page for an open toolbar. Release the old snapshot
    // first, as the horizontal path does: a low-heap re-store returns before freeing it, which
    // would leak ~48 KB and lose the panel-to-toolbar restore.
    discardOverlayPage();
    // Per page render, as renderContents() scopes it: a PNG deferred to the warm task must not
    // stay memoized as failed when the redraw after its decode comes round.
    ImageBlock::clearRenderFailures();
    const auto start = millis();
    if (vpage->isImagePage()) {
      shown = drawVerticalImagePage(*vpage, viewportWidth, viewportHeight, orientedMarginLeft, orientedMarginTop);
    } else {
      shown = drawVerticalTextPage(*vpage);
      if (shown.refineOnly) return;
    }
    // The image pixel cache outlives the page only for a gray refine already queued for it,
    // which reuses and then frees it. Otherwise it would sit resident for good: an image page
    // with no gray tones queues no refine, and a text page never touches the slot at all.
    if (imagePage_.queued() != imageRefineKey(verticalSection->currentPage)) {
      ImageBlock::releaseRenderCache();
    }
    LOG_DBG("ERS", "Rendered vertical page in %dms", millis() - start);
    // Drawn between two build slices: hand the build its headroom back, as the early render does.
    // The glyph caches this render filled would otherwise fragment the heap the layout continues
    // in (device log: text dropped, 475 pages for 368, after a menu and three turns mid-build).
    glyphWarm_.setBuildPaused(false);
    if (verticalSection->isBuilding()) {
      glyphWarm_.releaseRenderMemory();
      ImageBlock::releaseRenderCache();
      verticalSection->releasePageCache();
    }
    // The idle image refine (stepImageRefine()) counts its wait from here.
    lastRenderCompleteMs = millis();
  }

  presentVerticalPage(shown, viewportWidth, viewportHeight);
}

void EpubReaderActivity::presentVerticalPage(const ShownVerticalPage& shown, const uint16_t viewportWidth,
                                             const uint16_t viewportHeight) {
  // Async: start the waveform and return, so runPostRenderTail() below runs DURING the panel's
  // ~500ms refresh rather than after it. Worth ~450ms per turn.
  //
  // Contract: nothing between here and waitRefreshComplete() may touch the framebuffer. The tail
  // is safe (its glyph warm renders in scan mode, which draws nothing); popups, screenshots and
  // the image warm are not, and run after the wait.
  shownPageHasImages_ = shown.picturesShown;
  // Text anti-aliasing: gray planes after the B/W base, as renderPage() does. Not while the chapter
  // is still being laid out (the build holds the heap the strip scratch needs), and not on a page
  // with inline images, whose idle refine adds the text grays along with the images'.
  const auto grayscale = renderer.grayscaleCapabilities();
  const bool textAa = !shown.picturesShown && SETTINGS.textAntiAliasing && grayscale.supported() &&
                      grayscale.base != HalDisplay::GrayscaleBase::Combined && !verticalLoad_.loading();
  // An async B/W refresh is a valid base for the planes only where the panel says so (asyncBase);
  // elsewhere (the X4 Pro's UC8279) AA pages take the blocking displayGrayscaleBase() below.
  pageShownWithGrays = textAa || (shown.picturesShown && grayscale.supported());
  const bool overlapRefresh =
      !shown.picturesShown && renderer.supportsAsyncRefresh() && (!textAa || grayscale.asyncBase);
  const uint32_t grayInputStamp = yield_.stamp();
  if (!shown.picturesShown) {  // image pages already displayed (double-fast + grayscale planes)
    renderStatusBar();
    // A cleanup refresh is never overlapped: its preconditioning must run before the planes.
    if (textAa && (pagesUntilFullRefresh <= 1 || !overlapRefresh)) {
      ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
    } else {
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, overlapRefresh);
    }
  }
  // A blocking base (no overlap window): the grays go up right behind it, ahead of the tail's
  // next-page work, so they land as soon after the text as on a horizontal page. The pass checks
  // for input between its steps, so a turn pressed meanwhile is not held behind it.
  if (textAa && !overlapRefresh) {
    yield_.watchFrom(grayInputStamp);
    renderVerticalGrayPlanes(/*withText=*/true, /*withImages=*/false);
  }
  // A vertical page counts as rendered too: the book becomes Continue Reading / Recent once
  // it has shown one (rememberBookOnceRendered).
  markPageRendered();
  runPostRenderTail(viewportWidth, viewportHeight, /*vertical=*/true, 0, 0);

  // End of the overlap window. Everything past this point may draw: the popups below, the
  // screenshot's framebuffer read, and the image warm's cache decode.
  if (overlapRefresh || shown.refreshRunning) renderer.waitRefreshComplete();

  if (textAa && overlapRefresh) {
    yield_.watchFrom(grayInputStamp);  // a key pressed since the render abandons the grays
    renderVerticalGrayPlanes(/*withText=*/true, /*withImages=*/false);
  }

  finishPageRender(viewportWidth, viewportHeight);
}

void EpubReaderActivity::handleHorizontalPageReadFailure(const bool lowHeap) {
  if (keepChapterAfterFailedRead(lowHeap, /*canReadAgain=*/true)) return;
  LOG_ERR("ERS", "Page %d of %u still unreadable, clearing section cache", section->currentPage,
          static_cast<unsigned>(section->pageCount));
  placeToOpen.setPage(section->currentPage);
  // Abandon (not suspend) any active build BEFORE clearing: clearCache deletes the files,
  // and the destructor's suspend would otherwise commit tables into a deleted handle.
  section->abandonBuild(/*keepPartial=*/false);
  section->clearCache();
  section.reset();
  requestChapterReload();
  showPendingSyncSaveError();
}

void EpubReaderActivity::renderHorizontalPage(const ReaderRenderSpec& renderSpec, const int orientedMarginTop,
                                              const int orientedMarginLeft) {
  if (failedSectionSpineIndex == currentSpineIndex) {
    // This spine index failed to build and no new try was asked for -- show a real error instead of
    // silently re-attempting the same expensive build every render (see failedVerticalSpineIndex).
    showPageLoadError();
    return;
  }

  if (!section && !loadHorizontalChapter(renderSpec)) return;
  if (!layOutPageToShow(renderSpec)) return;

  // Apply a deferred settings-change reposition now that the real page count is known (a no-op for
  // a plain resume / unchanged pagination). If still building, this defers to loop() on completion.
  applyDeferredReposition();

  renderer.clearScreen();
  pageBufferStale = false;

  if (section->pageCount == 0) {
    LOG_DBG("ERS", "No pages to render");
    showChapterNotice(tr(STR_EMPTY_CHAPTER));
    autoTurn.stop();
    showPendingSyncSaveError();
    return;
  }

  if (section->currentPage < 0 || section->currentPage >= section->pageCount) {
    LOG_DBG("ERS", "Page out of bounds: %d (max %d)", section->currentPage, section->pageCount);
    showChapterNotice(tr(STR_OUT_OF_BOUNDS));
    autoTurn.stop();
    showPendingSyncSaveError();
    return;
  }

  updateBookmarkFlag();

  {
    // Unified page read: the in-progress build's in-RAM table if it has reached the page,
    // otherwise the on-disk file (finalized section, or a partial from a previous session).
    bool lowHeap = false;
    currentPageVisibleOffset.reset();  // it belongs to the page shown before
    auto p = section->loadPage(section->currentPage, &lowHeap);
    if (!p) {
      handleHorizontalPageReadFailure(lowHeap);
      return;
    }
    forgetPageReadFailures();

    // A page that loads without error but draws nothing is indistinguishable from a render
    // fault on screen, so name it. Only the fault is logged -- this runs on every page turn.
    if (p->elements.empty()) {
      LOG_ERR("ERS", "Page %d of %u loaded with 0 elements (building=%d partial=%d complete=%d)", section->currentPage,
              static_cast<unsigned>(section->pageCount), section->isBuilding() ? 1 : 0, section->isPartial() ? 1 : 0,
              section->isBuildComplete() ? 1 : 0);
    }

    // Cache this page's content offset (read alongside the page, no extra file open) so
    // saveProgress and addBookmark can use it without reopening section.bin.
    currentPageVisibleOffset = p->visibleTextOffset;

    pageLinks_.take(*p, orientedMarginTop, orientedMarginLeft);

    const auto start = millis();
    const bool grayscaleRefineOnly = imagePage_.takeRequest(imageRefineKey(section->currentPage));
    renderContents(std::move(p), orientedMarginTop, orientedMarginLeft,
                   /*glyphsAlreadyWarm=*/glyphWarm_.horizontalWarm(section->currentPage), grayscaleRefineOnly);
    LOG_DBG("ERS", "Rendered page in %dms", millis() - start);
    lastRenderCompleteMs = millis();
    markPageRendered();
  }
  runPostRenderTail(renderSpec.viewportWidth, renderSpec.viewportHeight, /*vertical=*/false, orientedMarginLeft,
                    orientedMarginTop);
  finishPageRender(renderSpec.viewportWidth, renderSpec.viewportHeight);
}

void EpubReaderActivity::drawPopupOverPage(const char* message) const {
  // A black-and-white redraw of the same page (a vertical chapter reloading) keeps the grays of the
  // refresh before it on the glass, so the text setting counts too.
  ReaderUtils::drawPopupOverPage(renderer, message, pageShownWithGrays || SETTINGS.textAntiAliasing);
}

void EpubReaderActivity::finishPageRender(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  if (pendingSyncSaveError) {
    pendingSyncSaveError = false;
    drawPopupOverPage(tr(STR_SAVE_PROGRESS_FAILED));
  }

  // The page is in the framebuffer: a panel picked from the menu may now open over it.
  if (panelAfterRender.load(std::memory_order_relaxed) != PanelAfterRender::None) {
    panelPageReady.store(true, std::memory_order_release);
  }

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }

  if (bookmarks_.messageVisible()) {
    drawPopupOverPage(I18N.get(bookmarks_.messageText()));
  }

  // Warm the NEXT page's image pixel cache while this page is on screen, so landing on a full-page
  // illustration is a cache read + FAST pass instead of a multi-second decode. Cancellable per
  // decode block the moment any input or queued render arrives.
  // Not while a vertical chapter is still building between frames: a decode needs the heap it lays out in.
  if (!verticalLoad_.loading()) {
    warmNextPageImageCache(viewportWidth, viewportHeight);
  }

  // Glyphs of a damaged .cpfont draw as blanks; say why, once per loaded font.
  if (SdCardFont::takeCorruptGlyphNotice()) {
    showFontDamagedMessage = true;
    fontDamagedMessageTime = millis();
  }
  if (showFontDamagedMessage) {
    drawPopupOverPage(tr(STR_FONT_DAMAGED));
  }

  if (clippings_.messageVisible()) {
    drawPopupOverPage(I18N.get(clippings_.messageText()));
  }

  // The page is back in the framebuffer, unless the next chapter's build lent it after the page was drawn.
  pageBufferStale = renderer.frameBufferContentsStale();

  // Toolbar menu: overlay the toolbar / panel on top of the freshly rendered page.
  const bool menuDrawn = panel_.drawn() && usesToolbarMenu();
  if (menuDrawn && pageBufferStale) {
    requestUpdate();  // opened while that build ran: the page must be drawn again first
  } else if (menuDrawn) {
    // The page just re-rendered under the overlay: refresh the snapshot that
    // backs panel->toolbar restores (any previous copy is stale). Not while the
    // chapter is still being built in slices (a live Text/Page change) on a board
    // without PSRAM: the copy would take the heap the build needs, and the panels
    // re-render the page without one. With PSRAM the copy lives there.
    const bool building = verticalLoad_.loading() || (chapter() && chapter()->isBuilding());
    if (building && !HalMemory::hasPsram()) {
      discardOverlayPage();
    } else {
      // The font caches keep their arenas while heap looks plentiful; the snapshot is about to
      // take 48 KB of it, so give them back first.
      glyphWarm_.releaseRenderMemory();
      storeOverlayPage();
    }
    renderOverlay();
    panel_.dropOwed();  // painted: an owed paint would repeat it
    // An open option picker rides on top of the freshly drawn panel.
    if (overlayPopup.isActive()) overlayPopup.render(renderer);
    // FAST, same as openOverlay: HALF's inverting pass flashes the sheet
    // (white, in night mode) on every repaint under an open panel. Any AA
    // residue a FAST differential leaves under the chrome has not shown in
    // practice; restore a HALF cleanup here if text ever visibly ghosts
    // through the sheet (see #2190 for the mechanism).
    pushOverlayRefresh();
  }
}

// Speculative + bookkeeping work that runs while the finished page is on screen. Order and gating
// here are load-bearing; see RenderYield::turnRequested() for the rule.
void EpubReaderActivity::runPostRenderTail(const uint16_t viewportWidth, const uint16_t viewportHeight,
                                           const bool vertical, const int marginLeft, const int marginTop,
                                           const bool keptEarlyPage) {
  const bool skimming = yield_.turnRequested();

  // FIRST, and not gated on `skimming`. Builds the next chapter's section cache while the last pages of this
  // one are on screen; without it a chapter transition pays a multi-second foreground build with
  // an Indexing popup. It only does work on a chapter's closing pages -- which are exactly the
  // pages a reader skims through, so gating it on `skimming` suppressed it whenever it mattered.
  //
  // Must precede the warm below: it calls releaseAllFontMemory() before building, which empties
  // the mini-font cache and would discard a warm done first.
  //
  // Nothing speculative while this chapter's own vertical build is still running between frames:
  // its working set is resident, and every allocation here fragments the heap it lays out in
  // (device log: a tail running between slices left the build dropping text, 636 pages for 368).
  const bool chapterBuilding = verticalLoad_.loading();
  // Nor under an open toolbar or panel: the build lends the framebuffer the chrome is painted on.
  if (!chapterBuilding && !panel_.drawn()) silentIndexNextChapterIfNeeded(viewportWidth, viewportHeight);
  // That build lent the framebuffer. Put the page back for what is drawn over it next: the toolbar, or a
  // transparent sleep screen. Only with no refresh running, and before the warm, whose glyphs it would drop.
  if (keptEarlyPage && renderer.frameBufferContentsStale() && !yield_.turnRequested()) drawVerticalPageIntoBuffer();

  // The build above can run for seconds. Input may have arrived after the first sample, so check
  // again before starting another speculative SD/font operation in front of that request.
  const bool skipPrewarm = skimming || chapterBuilding || yield_.turnRequested();

  // Warm the neighbouring page's glyphs so the next turn renders from RAM instead of paying the
  // scan plus SD bulk load at button time. Direction-adaptive: the next page after a forward
  // turn, the previous after a backward one.
  //
  // Gated on `skimming`: this prepares a page a rapidly-paging reader will skip past, and it runs
  // on the render task, so it delays the turn being waited on (~430ms, mostly the mini-kern
  // build).
  const bool forward = lastTurnForward_.load(std::memory_order_relaxed);
  if (vertical) {
    const bool pageChanged = glyphWarm_.verticalPageChanged();
    const int drawn = glyphWarm_.lastDrawnVertical();
    const int warmTarget = forward ? drawn + 1 : drawn - 1;
    if (!skipPrewarm && pageChanged && warmTarget >= 0 && warmTarget < verticalSection->pageCount) {
      glyphWarm_.warmNeighbour(*verticalSection, warmTarget, effectiveReaderFontId());
    }
#ifdef BOARD_HAS_PSRAM
    // On a chapter's last page, warm the next chapter's first page: its glyphs stay in the PSRAM
    // TTF cache, so the chapter change does not load them at button time.
    else if (!skipPrewarm && pageChanged && forward && warmTarget == verticalSection->pageCount &&
             currentSpineIndex + 1 < epub->getSpineItemsCount()) {
      auto next = makeUniqueNoThrow<VerticalSection>(epub, currentSpineIndex + 1, renderer);
      if (next && next->loadSectionFile(readerSpec(viewportWidth, viewportHeight))) {
        if (const VerticalPage* p = next->getPage(0); p && !p->isImagePage()) {
          glyphWarm_.load(*p, effectiveReaderFontId());
        }
      }
    }
#endif
  } else {
    glyphWarm_.horizontalPageDrawn();
    if (!skipPrewarm) {
      glyphWarm_.warmNeighbour(*section, forward ? section->currentPage + 1 : section->currentPage - 1,
                               effectiveReaderFontId(), marginTop, marginLeft, !useFurigana());
    }
  }

  // Never gated on `skimming`. The saved record is not write-only -- render()'s progress-sync path
  // restores position from it, so leaving it stale through a skim lets a sync snap the reader back
  // to the last page actually written.
  //
  // It IS gated on the position having changed: writeAtomic() is several FAT ops for 6 bytes, and
  // render() also runs for menu, bookmark and screenshot re-renders, which move nothing. Every
  // real page turn changes `page`, so durability is unaffected.
  //
  // Horizontal reports estimatedTotalPages(), not pageCount: during a partial build the estimate
  // is the meaningful total, and it moving is itself worth persisting. Compare against the same
  // value that gets stored, or the guard never settles.
  //
  // Also saved after following a link: footnote links and contents-page links cannot be told apart,
  // and after a contents link this is the page being read. Back returns through the link stack.
  const int page = chapter()->currentPage;
  const int pageCount = chapter()->estimatedTotalPages();
  const SavedRecord now{currentSpineIndex, page, pageCount, bookSettings_.verticalByte(), bookSettings_.furiganaByte()};
  if (now != lastSaved_) {
    saveProgress(currentSpineIndex, page, pageCount);
  }
}

void EpubReaderActivity::warmNextPageImageCache(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  const auto spec = [&] { return readerSpec(viewportWidth, viewportHeight); };
  const auto refinePending = [this] { return imagePage_.pending(); };
  const auto redraw = [this] { requestUpdate(); };
  const CallRef<ReaderRenderSpec> specRef(spec);
  const CallRef<bool> refineRef(refinePending);
  const CallRef<void> redrawRef(redraw);
  imageWarm_.run({.epub = epub,
                  .spine = currentSpineIndex,
                  .section = section.get(),
                  .verticalSection = verticalSection.get(),
                  .vertical = useVerticalText(),
                  .viewportWidth = viewportWidth,
                  .viewportHeight = viewportHeight,
                  .fontId = effectiveReaderFontId(),
                  .rotatedReserve = readerBottomReserve(/*verticalMode=*/false),
                  .forward = lastTurnForward_.load(std::memory_order_relaxed),
                  .spec = specRef,
                  .refinePending = refineRef,
                  .redraw = redrawRef},
                 yield_);
}

void EpubReaderActivity::renderContents(std::unique_ptr<Page> page, const int orientedMarginTop,
                                        const int orientedMarginLeft, const bool glyphsAlreadyWarm,
                                        const bool grayscaleRefineOnly) {
  PageRenderTimes times;
  times.start = millis();
  const uint32_t inputStamp = yield_.stamp();
  const int fontId = effectiveReaderFontId();
  const PlacedPage at{*page, fontId, orientedMarginTop, orientedMarginLeft};
  // The failure memo is scoped to ONE page render (the BW double-refresh plus every grayscale
  // band pass), so a transient decode failure is retried on the next page rather than remembered.
  ImageBlock::clearRenderFailures();

  // The image pixel-cache RAM slot lives for exactly one page render (it feeds
  // the BW double-refresh and every grayscale band pass); release it on every
  // exit so nothing stays resident across page turns.
  struct PxcSlotGuard {
    ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
  } pxcSlotGuard;

  // Font prewarm: scan pass accumulates text, then prewarm, then real render. Skipped when the
  // idle next-page warm already loaded this page's glyphs (glyphWarm_) -- the cache is
  // warm, so we go straight to the real render instead of paying the scan + SD bulk load again
  // at button time. The scope must stay alive for the WHOLE function so its warm survives the
  // real render below and clears only at function exit (via the optional's destructor);
  // scoping it to just the prewarm block would clear the cache before the real render and
  // defeat the prewarm. In the already-warm case no scope is created, so the idle warm's cache
  // persists (the next idle warm clears and rebuilds it).
  auto* fcm = renderer.getFontCacheManager();
  std::optional<FontCacheManager::PrewarmScope> prewarm;
  if (!grayscaleRefineOnly && !glyphsAlreadyWarm && fcm) {
    prewarm.emplace(fcm->createPrewarmScope());
    page->render(renderer, fontId, orientedMarginLeft, orientedMarginTop, !useFurigana());  // scan pass
    // Scan the status bar too: a CJK book/chapter title redirected to the SD
    // fallback font joins the page's single batch prewarm instead of triggering
    // its own SD pass after the scope ends.
    renderStatusBar();
    prewarm->endScanAndPrewarm();
  }
  // Measures words, so it needs the glyphs loaded above.
  if (!grayscaleRefineOnly)
    tapText_.record(renderer, *page, fontId, orientedMarginTop, orientedMarginLeft, !useFurigana());
  times.prewarm = millis();

  const ImageDither dither(renderer);
  const bool pageHasImages = !dither.on && page->hasImages();
  // Images keep every gray level on panels that otherwise render the text
  // overlay with fewer.
  struct FullToneScope {
    ~FullToneScope() { display.setOverlayFullTone(false); }
  } fullToneScope;
  display.setOverlayFullTone(pageHasImages);
  shownPageHasImages_ = pageHasImages;
  // Under the open toolbar the chrome's FAST push follows, and on Xteink panels
  // closing it re-renders the page with grays anyway: skip the gray pass here.
  const bool underToolbar = panel_.drawn() && usesToolbarMenu() && ReaderUtils::xteinkClassPanel();
  const bool needsTextGrayscale = SETTINGS.textAntiAliasing && !underToolbar;
  pageShownWithGrays = (needsTextGrayscale || pageHasImages) && renderer.grayscaleCapabilities().supported();
  if (pageHasImages) {
    showHorizontalImagePage(at, needsTextGrayscale, grayscaleRefineOnly);
    LOG_DBG("ERS", "Page render (images): prewarm=%lums total=%lums refine=%d", times.prewarm - times.start,
            millis() - times.start, grayscaleRefineOnly);
    return;
  }
  showHorizontalTextPage(at, needsTextGrayscale, inputStamp, times);
}

void EpubReaderActivity::drawHorizontalGrayPlane(const PlacedPage& at, const bool absolute, const bool withText) {
  // Absolute and A4 gray planes replace the full page, including its clipping highlights and status bar.
  const bool wholePage = absolute || BoardConfig::isEegoA4();
  if (wholePage) drawClippingHighlights(at.page, at.fontId, at.marginTop, at.marginLeft);
  if (absolute || withText) {
    ReaderPageRender::draw(renderer, at.page, at.fontId, at.marginLeft, at.marginTop, !useFurigana());
  } else {
    at.page.renderImages(renderer, at.fontId, at.marginLeft, at.marginTop);
  }
  if (wholePage) renderStatusBar();
}

void EpubReaderActivity::showHorizontalImagePage(const PlacedPage& at, const bool textGrays, const bool refineOnly) {
  const bool absolute = !gpio.deviceIsX3() &&
                        (display.getController() == HalDisplay::Controller::UC8279 || BoardConfig::isPicco()) &&
                        renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  const auto grayscale = renderer.grayscaleCapabilities(absolute ? HalDisplay::GrayscaleMode::Absolute
                                                                 : HalDisplay::GrayscaleMode::Overlay);
  ReaderImagePage::Spec spec;
  spec.key = imageRefineKey(section->currentPage);
  spec.refineOnly = refineOnly;
  spec.absolute = absolute;
  spec.gray.strips = grayscale.stripUploads;
  spec.gray.stripRows = 160;  // every strip re-reads the image's whole pixel cache
  spec.gray.clear = absolute ? 0xFF : 0x00;
  spec.gray.absolute = absolute;
  spec.gray.resyncIfSkipped = absolute;
  const auto drawPage = [&]() NO_LOCK_CHECK {
    drawClippingHighlights(at.page, at.fontId, at.marginTop, at.marginLeft);
    ReaderPageRender::draw(renderer, at.page, at.fontId, at.marginLeft, at.marginTop, !useFurigana());
    renderStatusBar();
  };
  const auto drawPlane = [&]() NO_LOCK_CHECK { drawHorizontalGrayPlane(at, absolute, textGrays); };
  const auto wantsGray = [&] {
    // Text AA has gray tones of its own; otherwise only images that are not 1-bit BMPs do.
    return textGrays || std::any_of(at.page.elements.begin(), at.page.elements.end(), [](const auto& el) {
             return el->getTag() == TAG_PageImage &&
                    ReaderImagePage::hasGrayTones(static_cast<const PageImage&>(*el).getImageBlock().getImagePath());
           });
  };
  imagePage_.present(spec, CallRef<void>(drawPage), CallRef<void>(drawPlane), CallRef<bool>(wantsGray),
                     {pagesUntilFullRefresh, forcedRefreshPending});
}

bool EpubReaderActivity::drawHorizontalTextPage(const PlacedPage& at) {
  // A restored snapshot may carry highlights; assume it does so EEGO A4 keeps separate plane passes.
  bool drewClippingHighlights = true;
  if (!restorePageSnapshot()) {
    drewClippingHighlights = drawClippingHighlights(at.page, at.fontId, at.marginTop, at.marginLeft);
    ReaderPageRender::draw(renderer, at.page, at.fontId, at.marginLeft, at.marginTop, !useFurigana());
    savePageSnapshot();
  }
  pageSnapshotArmed_ = false;  // a panel opened from this page arms it again
  renderStatusBar();
  return drewClippingHighlights;
}

void EpubReaderActivity::showHorizontalTextPage(const PlacedPage& at, const bool textGrays, const uint32_t inputStamp,
                                                PageRenderTimes& times) {
  forcedRefreshPending = false;
  const bool drewClippingHighlights = drawHorizontalTextPage(at);
  times.bwRender = millis();

  const auto grayscale = renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Overlay);
  // Whole-plane buffering only pays when the BW refresh genuinely runs async
  // underneath it; on blocking panels (X3) it would just spend ~50 KB for the
  // identical serial timing.
  const bool overlapRefresh = textGrays && grayscale.stripUploads && grayscale.asyncBase;
  // Paper Mono and EEGO A4 (no other panel combines): defer the B/W base activation so
  // the gray planes join it in a single waveform. Displaying the base
  // separately makes the gray pass re-drive the whole text body, a visible
  // flash on every AA page.
  const bool combinedGrayscaleBase =
      textGrays && grayscale.stripUploads && grayscale.base == HalDisplay::GrayscaleBase::Combined;
  if (!combinedGrayscaleBase && overlapRefresh && pagesUntilFullRefresh > 1) {
    // Async form: start the waveform and return so the grayscale plane rendering
    // below overlaps the panel's refresh time instead of following it.
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, /*async=*/true);
  } else if (textGrays) {
    ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
  } else {
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  }
  times.display = millis();

  const auto logTimes = [&times](const char* kind) {
    LOG_DBG("ERS", "Page render%s: prewarm=%lums bw_render=%lums display=%lums total=%lums", kind,
            times.prewarm - times.start, times.bwRender - times.prewarm, times.display - times.bwRender,
            millis() - times.start);
  };
  if (!textGrays) {
    logTimes("");
    return;
  }

  const auto drawPlane = [&]() NO_LOCK_CHECK { drawHorizontalGrayPlane(at, /*absolute=*/false, /*withText=*/true); };
  const auto cancel = [&] { return yield_.inputSince(inputStamp); };
  const ReaderGrayPass::Draw draw(drawPlane);
  const ReaderGrayPass::Cancel cancelled(cancel);
  ReaderGrayPass::Spec spec;
  spec.strips = grayscale.stripUploads;
  if (!spec.strips) {
    grayPass_.run(spec, draw, cancelled, pagesUntilFullRefresh);
    logTimes("");
    return;
  }

  // Strip uploads leave the BW framebuffer intact, so no full-frame storeBwBuffer is needed. The page is
  // drawn once per band and plane, but renderCharImpl culls out-of-band glyphs before decode so the cost
  // stays close to one render.
  // EEGO A4 draws clipping highlights differently in each plane, so it can't draw both at once.
  const bool onePass = !drewClippingHighlights || !BoardConfig::isEegoA4();
  const auto buffered = grayPass_.runBuffered(overlapRefresh, onePass, draw, cancelled);
  if (buffered.buffers > 0) {
    const auto& t = buffered.times;
    LOG_DBG("ERS",
            "Page render (tiled async): prewarm=%lums bw_render=%lums display=%lums gray_render=%lums "
            "wait=%lums gray_write=%lums gray_display=%lums cleanup=%lums total=%lums "
            "(planes buffered: %d) cancelled=%d",
            times.prewarm - times.start, times.bwRender - times.prewarm, times.display - times.bwRender,
            t.drawn - times.display, t.waited - t.drawn, t.written - t.waited, t.displayed - t.written,
            t.synced - t.displayed, t.synced - times.start, buffered.buffers, buffered.cancelled);
    return;
  }
  // Per-strip scratch tier: blocking panels (X3) and the OOM fallback.
  // The BW refresh ran the shadow-free async path (or, on the combined base, its activation is
  // still deferred), so the controller's differential baseline must be re-synced even when no
  // plane could be drawn -- the cleanup also commits a deferred combined base.
  spec.resyncIfSkipped = overlapRefresh || combinedGrayscaleBase;
  grayPass_.run(spec, draw, cancelled, pagesUntilFullRefresh);
  logTimes(" (tiled)");
}

void EpubReaderActivity::renderVerticalPageBody(const VerticalPage& vpage, const bool glyphsAlreadyWarm,
                                                const bool imagesOnly) {
  const ImageDither dither(renderer);
  if (!imagesOnly && !glyphsAlreadyWarm) glyphWarm_.load(vpage, effectiveReaderFontId());
  // Same origin derivation as render(): vertical text only needs the top-left corner, but
  // getOrientedViewableTRBL fills all four edges -- right/bottom are intentionally unused here.
  int marginTop, marginLeft;
  [[maybe_unused]] int marginRight, marginBottom;
  renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
  marginTop += SETTINGS.screenMargin;
  marginLeft += SETTINGS.screenMargin;
  if (imagesOnly) {
    VerticalTextBlock(vpage).renderImages(renderer, marginLeft, marginTop);
    return;
  }
  // Under the text, B/W pass only: the gray planes refine ink, and a dithered highlight there
  // would read as a smudge.
  if (renderer.getRenderMode() == GfxRenderer::BW) drawVerticalClippingHighlights(vpage, marginTop, marginLeft);
  ReaderPageRender::draw(renderer, vpage, effectiveReaderFontId(), marginLeft, marginTop, !useFurigana());
  pageLinks_.draw(vpage, effectiveReaderFontId(), marginTop, marginLeft);
}

void EpubReaderActivity::collectVerticalPageLinks(const VerticalPage& vpage) {
  // Without PSRAM the paused layout needs this memory; the kept page collects them when it is done.
  if (verticalSection && verticalSection->isBuilding() && !HalMemory::hasPsram()) {
    pageLinks_.release();
    return;
  }
  int marginTop, marginLeft;
  clippingMargins(marginTop, marginLeft);
  pageLinks_.collect(vpage, effectiveReaderFontId(), marginTop, marginLeft, mappedInput.hasTouch());
}

void EpubReaderActivity::renderVerticalGrayPlanes(const bool withText, const bool withImages) {
  if (const VerticalPage* vpage = verticalSection ? verticalSection->getPage() : nullptr) {
    // Every strip re-reads an image's whole pixel cache, so images take the taller strip; text culls
    // out-of-band glyphs and stays on the smaller scratch.
    // The post-render tail warms the next page, which evicts this one's glyphs: without them every
    // strip of every plane loads its glyphs from SD one at a time.
    if (withText && !glyphWarm_.verticalWarm(verticalSection->currentPage)) {
      glyphWarm_.warm(*vpage, verticalSection->currentPage, effectiveReaderFontId());
    }
    ReaderGrayPass::Spec spec;
    spec.strips = renderer.supportsStripGrayscale();
    spec.stripRows = withImages ? 160 : 80;
    const auto drawPlane = [&]() NO_LOCK_CHECK {
      renderVerticalPageBody(*vpage, /*glyphsAlreadyWarm=*/true, /*imagesOnly=*/!withText);
    };
    const auto cancel = [this] { return yield_.shouldStop(); };
    grayPass_.run(spec, ReaderGrayPass::Draw(drawPlane), ReaderGrayPass::Cancel(cancel), pagesUntilFullRefresh);
  }
  if (withImages) {
    ImageBlock::releaseRenderCache();
    // Image grays leave charge a plain FAST diff cannot clear; the next page takes the HALF cleanup.
    pagesUntilFullRefresh = 1;
  }
}

void EpubReaderActivity::earlyRenderVerticalPageThunk(void* ctx, const VerticalPage& page, const int pageIndex) {
  static_cast<EpubReaderActivity*>(ctx)->earlyRenderVerticalPage(page, pageIndex);
}

void EpubReaderActivity::earlyRenderVerticalPage(const VerticalPage& page, const int pageIndex) {
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  const auto start = millis();
  earlyPageText_ = page.visibleTextOffset;
  // Update the shown-page index BEFORE drawing (the render takes 0.7-3s): a button press
  // during the render should target the page AFTER this one, not re-request this one
  // (observed on device as the same page rendering twice back-to-back).
  // The full build reaching the page the preview build already drew: same text from the same
  // offset, so the screen is already right.
  const auto match = earlyPage_.takePreview(pageIndex, page.visibleTextOffset, page.glyphs.size());
  if (match == EarlyPage::PreviewMatch::Same) {
    verticalLoad_.reachPage(pageIndex);
    if (verticalSection) verticalSection->currentPage = pageIndex;
    return;
  }
  if (match == EarlyPage::PreviewMatch::Differs) {
    LOG_DBG("ERS", "Anchor page differs from the preview (page %d, start %u); drawing it", pageIndex,
            static_cast<unsigned>(page.visibleTextOffset));
  }
  verticalLoad_.reachPage(pageIndex);
  if (leavingReader()) return;
  earlyPage_.notePage(page.visibleTextOffset, page.glyphs.size());
  // Renders between build slices (the menu opening over this page) draw the section's current page.
  if (verticalSection) verticalSection->currentPage = pageIndex;
  renderer.clearScreen();
  pageBufferStale = false;
  glyphWarm_.setBuildPaused(true);  // the build is paused mid-layout; prewarm keeps its high floor
  const bool skipPrewarm = !ReaderGlyphWarm::fitsBesideBuild(page);
  ImageBlock::clearRenderFailures();
  // glyphsAlreadyWarm only skips the prewarm; unwarmed glyphs then load on demand.
  renderVerticalPageBody(page, /*glyphsAlreadyWarm=*/skipPrewarm);
  glyphWarm_.setBuildPaused(false);
  collectVerticalPageLinks(page);
  // Which page a bookmark is on needs the chapter's page count: keepEarlyPage() adds the mark.
  bookmarks_.clearPageFlag();
  // Into the SAME buffer as the page and before the single displayBuffer() below, so it costs no extra
  // refresh. Safe mid-build: renderStatusBar() reads estimatedTotalPages() and marks an estimate with
  // "~". Without it the bar is absent for a vertical chapter's first pages, until the build ends and
  // ordinary renders take over (horizontal has no early-render path).
  renderStatusBar();
  // An open toolbar or panel (a size change from the Text panel) stays on screen: snapshot the new
  // page under it for the panel steps that restore it, then draw the chrome into the same refresh.
  if (panel_.drawn() && usesToolbarMenu() && toolbarUi) {
    discardOverlayPage();
    if (HalMemory::hasPsram()) {
      storeOverlayPage();
    }
    renderOverlay();
    if (overlayPopup.isActive()) overlayPopup.render(renderer);
    panel_.dropOwed();
  }
  // A relayout in place owes the HALF pass (see reflowIfLayoutChanged()): the early page takes it, so
  // the page after the build is not drawn again only to clear the old layout.
  ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  endOverlayGrayFrame();
  verticalLoad_.markPageDrawn();
  earlyPage_.drawn(renderer.frameBufferLoanCount());
  // The build resumes the moment this returns and needs its headroom back: the prewarm above
  // re-claimed font page slots and the glyph slab that the build path released before starting,
  // and an image on the page loaded up to 96 KB of pixel cache that nothing else frees mid-build.
  glyphWarm_.releaseRenderMemory();
  ImageBlock::releaseRenderCache();
  LOG_DBG("ERS", "Early first render of page %d in %dms", pageIndex, millis() - start);
}

bool EpubReaderActivity::repaintEarlyPageIfNeeded() {
  // The early page's status bar shows an estimated page count ("~"); the next page drawn shows the
  // real one, so a changed count alone costs no refresh. Repaint only when the page must be drawn
  // again (an overlay closed over it, the build lent the framebuffer and handed it back white, or a
  // highlight or bookmark mark was missing).
  if (!renderer.hasFrameBuffer() || !earlyPage_.takeRepaint()) return true;
  if (!drawVerticalPageIntoBuffer()) return false;
  renderer.displayBuffer();
  return true;
}

bool EpubReaderActivity::drawVerticalPageIntoBuffer() {
  updateBookTotals(lastViewportWidth, lastViewportHeight);
  const VerticalPage* page = verticalSection ? verticalSection->getPage() : nullptr;
  if (!page) return false;
  renderer.clearScreen();
  renderVerticalPageBody(*page);
  ImageBlock::releaseRenderCache();
  renderStatusBar();
  return true;
}

void EpubReaderActivity::clippingMargins(int& top, int& left) const {
  int right, bottom;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  top += SETTINGS.screenMargin;
  left += SETTINGS.screenMargin;
}

ClippingPage EpubReaderActivity::clippingPage(const int page, const uint16_t pageCount) const {
  int top, left;
  clippingMargins(top, left);
  return {static_cast<uint16_t>(currentSpineIndex),
          static_cast<uint16_t>(page),
          pageCount,
          readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight)),
          effectiveReaderFontId(),
          top,
          left,
          !useFurigana()};
}

bool EpubReaderActivity::drawClippingHighlights(const Page& page, const int fontId, const int orientedMarginTop,
                                                const int orientedMarginLeft) const {
  if (!section || !CLIPPINGS.hasClippings() || section->currentPage < 0 || section->currentPage >= section->pageCount) {
    return false;
  }
  ClippingPage at = horizontalClippingPage();
  at.fontId = fontId;
  at.marginTop = orientedMarginTop;
  at.marginLeft = orientedMarginLeft;
  return clippings_.drawHighlights(page, at);
}

ClippingPage EpubReaderActivity::horizontalClippingPage() const {
  return clippingPage(section->currentPage, section->mayHaveMorePages() ? 0 : section->pageCount);
}

ClippingPage EpubReaderActivity::verticalClippingPage() const {
  return clippingPage(verticalSection->currentPage, verticalSection->isBuilding() ? 0 : verticalSection->pageCount);
}

// No check against pageCount: the page drawn during the layout is not counted yet.
void EpubReaderActivity::drawVerticalClippingHighlights(const VerticalPage& vpage, const int orientedMarginTop,
                                                        const int orientedMarginLeft) {
  shownHighlights_ = 0;
  if (!verticalSection || verticalSection->currentPage < 0) return;
  if (!CLIPPINGS.hasClippings() && !clippings_.hasLiveSelection()) return;
  ClippingPage at = verticalClippingPage();
  at.marginTop = orientedMarginTop;
  at.marginLeft = orientedMarginLeft;
  shownHighlights_ = clippings_.drawHighlights(vpage, at);
}

bool EpubReaderActivity::verticalHighlightsChanged() const {
  if (!verticalSection || !CLIPPINGS.hasClippings()) return false;
  const VerticalPage* page = verticalSection->getPage();
  return page && !page->isImagePage() && clippings_.highlightedCells(*page, verticalClippingPage()) != shownHighlights_;
}

bool EpubReaderActivity::bookmarkMarkChanged() {
  const bool shown = bookmarks_.pageBookmarked();
  updateBookmarkFlag();
  return bookmarks_.pageBookmarked() != shown && SETTINGS.statusBarSpec().textLaneVisible(halClock.hasTime());
}

void EpubReaderActivity::renderStatusBar() const {
  const auto [currentPage, pageCount, bookProgress] = chapterPageInfo();

  std::string title;

  int textYOffset = 0;
  const auto sb = SETTINGS.statusBarSpec();

  const auto note = linkNoteTitle.draw(sb.showsTitle(), bleturner::linkNote());
  if (note == bleturner::LinkNote::Connected) {
    const auto peer = bleturner::linked();
    char connected[64];
    snprintf(connected, sizeof(connected), tr(STR_BT_CONNECTED_TO), peer.name[0] != '\0' ? peer.name : peer.addr);
    title = connected;
  } else if (note == bleturner::LinkNote::LowMemory) {
    title = tr(STR_BT_LOW_MEMORY);
  } else if (note == bleturner::LinkNote::Unmapped) {
    title = tr(STR_BT_MAP_REMOTE);
  } else if (note != bleturner::LinkNote::None) {
    title = note == bleturner::LinkNote::Connecting ? tr(STR_BT_CONNECTING) : tr(STR_BT_FAILED);
  } else if (autoTurn.isActive()) {
    title = tr(STR_AUTO_TURN_ENABLED) + std::to_string(autoTurn.pagesPerMinute());

    // calculates textYOffset when rendering title in status bar
    const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();

    // offsets text if no status bar or progress bar only
    if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
      textYOffset += UITheme::getInstance().getMetrics().statusBarVerticalMargin;
    }

  } else if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
    // The lookup reads book.bin; a page render draws the bar several times.
    if (statusTitleSpine != currentSpineIndex && epub) {
      const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
      statusTitle = tocIndex != -1 ? epub->getTocItem(tocIndex).title : tr(STR_UNNAMED);
      statusTitleSpine = currentSpineIndex;
    }
    title = epub ? statusTitle : tr(STR_UNNAMED);
  } else if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE) {
    title = epub->getTitle();
  }

  // No chapter is open while the reader moves to the next one.
  const bool building = chapter() && chapter()->isBuilding();
  // Time left is measured in the unit the pace learns from, from the top of the page on screen (it
  // is still to be read): characters where the book has a count, else the share of the book's
  // bytes. Pages are the fallback while the position is unknown.
  int timeLeftSeconds = -1;
  if (sb.timeLeftMode != CrossPointSettings::TIME_LEFT_HIDE) {
    const float here = textProgress();
    const CharCount left = statusBarCharCount(sb.timeLeftMode == CrossPointSettings::TIME_LEFT_CHAPTER
                                                  ? CrossPointSettings::CHAR_COUNT_CHAPTER
                                                  : CrossPointSettings::CHAR_COUNT_BOOK);
    if (left.visible()) timeLeftSeconds = readingPace.secondsForChars(static_cast<uint32_t>(left.total - left.read));
    if (timeLeftSeconds < 0) {
      if (here >= 0.0f) {
        const float end = sb.timeLeftMode == CrossPointSettings::TIME_LEFT_CHAPTER ? bookTotals_.chapterEnd() : 1.0f;
        timeLeftSeconds = readingPace.secondsForProgress(std::max(0.0f, end - here) * 10000.0f);
      } else if (sb.timeLeftMode == CrossPointSettings::TIME_LEFT_CHAPTER) {
        timeLeftSeconds = readingPace.secondsForPages(std::max(1, pageCount - currentPage + 1));
      } else {
        timeLeftSeconds = readingPace.secondsForProgress(std::max(0.0f, 10000.0f - bookProgress * 100.0f));
      }
    }
  }
  GUI.drawStatusBar(renderer, EpubReaderUtils::shownBookPercent(bookProgress), currentPage, pageCount, title, 0,
                    textYOffset, true, bookmarks_.pageBookmarked(), building, timeLeftSeconds,
                    statusBarCharCount(sb.charCountMode));
}

CharCount EpubReaderActivity::statusBarCharCount(const uint8_t mode) const {
  const auto& totals = bookTotals_.chars();
  if (mode == CrossPointSettings::CHAR_COUNT_HIDE || !totals.valid || !chapter()) return {};
  // Both totals stay 0 until the chapter is laid out to its end.
  const uint32_t fileChars = chapter()->readableChars;
  const uint32_t fileVisibleChars = chapter()->visibleChars;
  const auto pageOffset = visibleOffsetForPage(shownPage(-1));
  if (fileChars == 0 || fileVisibleChars == 0 || !pageOffset) return {};
  const uint32_t inFile = CharCount::countedBefore(*pageOffset, fileChars, fileVisibleChars);

  const bool book = mode == CrossPointSettings::CHAR_COUNT_BOOK;
  const uint32_t total = book ? totals.bookTotal : totals.chapterTotal;
  const uint32_t read = std::min((book ? totals.bookBefore : totals.chapterBefore) + inFile, total);
  return {static_cast<int32_t>(read), static_cast<int32_t>(total),
          book ? totals.bookEstimated : totals.chapterEstimated};
}

int EpubReaderActivity::pageSnapshotIndex() const { return shownPage(-1); }

uint32_t EpubReaderActivity::pageSnapshotSignature() const {
  return readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight)) ^ (useFurigana() ? 1u : 0u);
}

void EpubReaderActivity::savePageSnapshot() {
  if (pageSnapshotIndex() < 0 || clippings_.hasLiveSelection() || !renderer.getFrameBuffer()) return;
  const size_t bytes = renderer.getBufferSize();
  if (!pageSnapshot_) {
    pageSnapshot_ = HalMemory::allocatePsram(bytes);  // null without PSRAM: no snapshot
    if (!pageSnapshot_) return;
  }
  memcpy(pageSnapshot_.get(), renderer.getFrameBuffer(), bytes);
  pageSnapshotSpine_ = currentSpineIndex;
  pageSnapshotPage_ = pageSnapshotIndex();
  pageSnapshotSignature_ = pageSnapshotSignature();
}

bool EpubReaderActivity::restorePageSnapshot() {
  if (!pageSnapshotArmed_ || !pageSnapshot_ || pageSnapshotIndex() < 0 || clippings_.hasLiveSelection() ||
      !renderer.getFrameBuffer() || pageSnapshotSpine_ != currentSpineIndex ||
      pageSnapshotPage_ != pageSnapshotIndex() || pageSnapshotSignature_ != pageSnapshotSignature()) {
    return false;
  }
  memcpy(renderer.getFrameBuffer(), pageSnapshot_.get(), renderer.getBufferSize());
  return true;
}

bool EpubReaderActivity::repaintPageForPanelThunk(void* ctx) {
  return static_cast<EpubReaderActivity*>(ctx)->repaintPageForPanel();
}

bool EpubReaderActivity::repaintPageForPanel() {
  bool drew = false;
  if (!verticalSection && lookupPageHeld_) {
    renderVerticalPageBody(lookupPage_);
    drew = true;
  } else if (verticalSection) {
    if (restorePageSnapshot()) {
      drew = true;
    } else if (const VerticalPage* page = verticalSection->getPage()) {
      renderVerticalPageBody(*page);
      drew = true;
    }
  } else if (section) {
    if (restorePageSnapshot()) {
      drew = true;
    } else if (const auto page = section->loadPage(section->currentPage)) {
      const ImageDither dither(renderer);
      ReaderPageRender::draw(renderer, *page, effectiveReaderFontId(), pageLinks_.marginLeft(), pageLinks_.marginTop(),
                             !useFurigana());
      drew = true;
    }
  }
  if (!drew) {
    // The page could not be re-faulted (low heap / read error). Report the failure so the panel
    // retries rather than keeping a cursor on a blank screen.
    LOG_ERR("ERS", "Word lookup: no page to repaint under the word cursor");
    return false;
  }
  renderStatusBar();
  return true;
}

#if CROSSPOINT_VECTOR_FONTS
namespace {
TtfEpdFont* snapshotFontLookup(void* ctx, const int fontId) {
  return static_cast<FontCacheManager*>(ctx)->getTtfFont(fontId);
}

void addScannedGlyph(void* ctx, const int fontId, const uint8_t style, const uint32_t codepoint) {
  static_cast<std::vector<PageGlyphSnapshot::Glyph>*>(ctx)->push_back({fontId, style, codepoint});
}
}  // namespace
#endif

void EpubReaderActivity::savePageGlyphSnapshot() {
#if CROSSPOINT_VECTOR_FONTS
  auto* fcm = renderer.getFontCacheManager();
  if (!epub || !fcm) return;
  const int fontId = effectiveReaderFontId();
  std::vector<PageGlyphSnapshot::Glyph> glyphs;
  if (verticalSection) {
    const VerticalPage* vpage = verticalSection->getPage();
    if (!vpage || vpage->isImagePage()) return;
    glyphs.reserve(vpage->glyphs.size() + 64);
    struct Visit {
      std::vector<PageGlyphSnapshot::Glyph>& glyphs;
      int fontId;
    } visit{glyphs, fontId};
    PageTextExtractor::forEachVerticalPageCharacter(
        *vpage, useFurigana(),
        [](void* ctx, const uint8_t style, const uint32_t codepoint) {
          auto& v = *static_cast<Visit*>(ctx);
          v.glyphs.push_back({v.fontId, style, codepoint});
        },
        &visit);
  } else if (section) {
    const auto page = section->loadPageAt(section->currentPage);
    if (!page) return;
    // A scan pass records every (font, style, codepoint) the page draws, headings included.
    auto scope = fcm->createPrewarmScope();
    page->render(renderer, fontId, 0, 0, !useFurigana());
    glyphs.reserve(512);
    scope.endScanAndVisit(&addScannedGlyph, &glyphs);
  } else {
    return;
  }
  PageGlyphSnapshot::save(epub->getCachePath(), glyphs, &snapshotFontLookup, fcm);
#endif
}

void EpubReaderActivity::restorePageGlyphSnapshot() {
#if CROSSPOINT_VECTOR_FONTS
  auto* fcm = renderer.getFontCacheManager();
  if (!epub || !fcm) return;
  const auto t0 = millis();
  const int restored = PageGlyphSnapshot::restore(epub->getCachePath(), &snapshotFontLookup, fcm);
  if (restored > 0) LOG_DBG("ERS", "Restored %d page glyphs in %lums", restored, millis() - t0);
#endif
}
