// The chapters of EpubReaderActivity: loading, building page by page, finding the page to show, and failed loads.

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <Epub/ChapterHtml.h>
#include <Epub/VerticalSection.h>
#include <Epub/parsers/AnchorTextOffset.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <TrustedTime.h>
#include <WiFi.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <optional>
#include <string>

#include "ChapterBuildGate.h"
#include "CrossPointState.h"
#include "EpubReaderActivity.h"
#include "ReaderUtils.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"

namespace {
// Below this largest free block a failed protected open is treated as memory, not the book. The
// same figure loadBook() uses to decide the heap needs clearing before a book loads.
constexpr uint32_t LOW_HEAP_REOPEN_BYTES = 64 * 1024;
}  // namespace

// Runs on the render task, under its lock, right before every chapter build. The page turner's
// radio holds about 50 KB while it runs, and no heap figure taken before a build tells whether the
// build fits next to it (X3: with the radio up, 55 KB free and a 47 KB block, a 6 KB chapter ran
// out of memory). So the radio stops for every build and starts again once the chapter is built
// and its page is shown. A radio that did not stop within the module's 3 s, or a start still
// settling, usually lets go soon after: the build waits up to BUILD_ROOM_WAIT_MS more, then is
// refused rather than run next to it. The stop finishes on the main loop (the module's tick) and
// the start on its own task; neither needs the render lock this task holds.
bool EpubReaderActivity::makeRoomForChapterBuild() {
  bool asked = false;
  const auto roomMade = [this, &asked] {
    // The first ask stops the radio. A later one asks again only once a start that was still
    // settling has left the radio up.
    if (!radioReleasedForBuild.load() && (!asked || !bleturner::status().starting)) {
      radioReleasedForBuild = bleturner::beforeChapterBuild() != bleturner::BuildRelease::NotHeld;
    }
    asked = true;
    return chapterBuildMayRun(bleturner::status());
  };
  const auto nowMs = [] { return static_cast<uint32_t>(millis()); };
  const auto nap = [](const uint32_t ms) { delay(ms); };
  if (waitForBuildRoom(roomMade, nowMs, nap, BUILD_ROOM_WAIT_MS, BUILD_ROOM_STEP_MS)) return true;
  LOG_ERR("ERS", "Bluetooth radio still holds the heap after %u ms; chapter build refused",
          static_cast<unsigned>(BUILD_ROOM_WAIT_MS));
  return false;
}

bool EpubReaderActivity::buildHeapBelowFloors() {
  // The heap the build's malloc and new draw from. With PSRAM, small requests fall back to it once
  // internal RAM runs out, so internal RAM alone paused builds for good (OnePage).
  const auto heap = HalMemory::getDefaultHeap();
  return heap.freeBytes < BACKGROUND_BUILD_MIN_FREE_HEAP || heap.largestBlockBytes < BACKGROUND_BUILD_MIN_MAX_ALLOC;
}

bool EpubReaderActivity::buildTickHeapGate() {
  // Below the floors: the tick is deferrable, so wait -- page-turn transients free up between
  // turns. Once per pause, trade the reloadable caches first.
  if (buildPolicy_.takeRelease(buildHeapBelowFloors())) glyphWarm_.releaseRenderMemory();
  return buildPolicy_.mayRun(buildHeapBelowFloors(), millis());
}

bool EpubReaderActivity::startSectionBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  glyphWarm_.forgetPages();
  return section->startBuild(spec, popupFn);
}

bool EpubReaderActivity::suspendSectionBuild() {
  const bool pagesLeft = section->suspendBuild();
  buildPolicy_.suspended();
  if (pagesLeft) return true;
  LOG_ERR("ERS", "Suspended build kept no pages; laying the chapter out again");
  if (!keepTextForOldPages(section->currentPage)) placeToOpen.setPage(section->currentPage);
  section.reset();
  requestChapterReload();
  return false;
}

void EpubReaderActivity::showBuildPopup() {
  // Mid-build indexing popup: only during onEnter's blocking build-to-target phase
  // (buildPopupPending), at most once, and only when the framebuffer isn't on loan.
  // If it fires while the loan is active (e.g. the parser's size-based call during
  // startBuild), pending stays set and the deadline check retries after the loan.
  if (!buildPopupPending || !renderer.hasFrameBuffer()) return;
  LOG_DBG("ERS", "Indexing popup for chapter %d", currentSpineIndex);
  GUI.drawPopup(renderer, tr(STR_INDEXING));
  // HALF-clear the popup when the page replaces it, else "INDEXING" ghosts.
  pagesUntilFullRefresh = 1;
  buildPopupPending = false;
}

// Lazily resume a partial's extension build once the reader nears its watermark. Far from
// it the rebuild is all cost (whole-chapter re-layout from page 0) and no benefit this
// session, so reopening a partial deliberately does NOT start it (see the deferral in
// buildHorizontalChapter()); crossing this margin is the signal that the reader will actually need pages
// past the watermark soon. Uses the last render's viewport so pagination matches the
// partial being extended.
//
// One non-blocking acquire, not peek()-then-lock: the two are not atomic, so the render task
// could take the mutex in between and turn the guarded acquire into a full block (#3652).
void EpubReaderActivity::stepPartialExtension() {
  RenderLock lock{RenderLock::Try{}};
  if (lock.held() && section && !section->isBuilding() && section->isPartial() && buildViewportWidth > 0 &&
      !buildPolicy_.givenUp(currentSpineIndex) && !bleturner::holdsHeap() && !panel_.isOpen() &&
      section->currentPage + partialRebuildStartMargin(section->pageCount) >= static_cast<int>(section->pageCount) &&
      !buildHeapBelowFloors()) {
    // Reuse the last render's viewport so the extension paginates identically to the partial.
    const ReaderRenderSpec buildSpec = readerSpec(buildViewportWidth, buildViewportHeight);
    // Starting can inflate the chapter in the lent framebuffer; redraw the page it whitened.
    const uint32_t loansBefore = renderer.frameBufferLoanCount();
    const bool started = startSectionBuild(buildSpec);
    if (renderer.frameBufferLoanCount() != loansBefore) {
      pageBufferStale = true;
      requestUpdate();
    }
    if (!started) {
      // Not fatal: the partial keeps serving its pages; crossing the watermark falls back to
      // the blocking extension in layOutPageToShow(). Don't retry every tick.
      buildPolicy_.extensionStartFailed();
      LOG_ERR("ERS", "Failed to start deferred partial extension build");
    } else {
      LOG_DBG("ERS", "Reader near partial watermark (%d/%d), resuming extension build", section->currentPage,
              section->pageCount);
    }
  }
}

// A vertical chapter build continues here after render() showed the reader's page: one slice per
// tick, so a menu or lookup press is handled before the next one. No heap gate, unlike
// stepSectionBuild(): this build is already under way and guards its own allocations, and
// pausing it would only keep its working set resident longer. Under an open toolbar or panel only
// while it has nothing to draw: a page served mid-build, or the loading notice, is drawn straight
// into the framebuffer the overlay paints over. A held button or finger goes first.
// Not in a frame that brought a press or release either: readerLoop() handles the input first, and a menu
// opening must not wait behind a slice or the render a finished build requests.
// Once the chapter is laid out and its page has rested, each tick checks one saved highlight or bookmark.
void EpubReaderActivity::stepVerticalBuild() {
  if (verticalLoad_.loading() && !ReaderUtils::inputHeld() && !mappedInput.wasAnyPressed() &&
      !mappedInput.wasAnyReleased()) {
    RenderLock lock{RenderLock::Try{}};
    const bool mayBuild =
        lock.held() && (!panel_.isOpen() || (verticalSection && verticalSection->pendingPageRequest() < 0 &&
                                             !verticalSection->buildNoticePending()));
    if (mayBuild) {
      const bool underPanel = panel_.isOpen();
      const uint32_t loansBefore = renderer.frameBufferLoanCount();
      const int pageBefore = verticalLoad_.page();
      tickVerticalBuild();
      // The build drew a page itself: its automatic-turn interval starts now, not at the request.
      if (verticalLoad_.page() > pageBefore) autoTurn.noteTurn();
      // An image probe that lent the framebuffer hands it back white. Under an overlay nothing is
      // repainted now: the page is redrawn when the overlay closes (closeOverlayToPage()).
      if (underPanel && renderer.frameBufferLoanCount() != loansBefore) {
        pageBufferStale = true;
      }
    }
  } else if (verticalChapterSeen() && (earlyPage_.marksOwed() || !savedVerticalText_.done(currentSpineIndex)) &&
             pageRest().lastedFor(SavedVerticalTextCheck::REST_MS, millis()) && !ReaderUtils::inputHeld() &&
             !mappedInput.wasAnyPressed() && !mappedInput.wasAnyReleased()) {
    // Never waits: the render task replaces the chapter.
    RenderLock lock{RenderLock::Try{}};
    if (lock.held() && verticalSection && chapterLaidOut()) {
      savedVerticalText_.step(*verticalSection, currentSpineIndex, epub->getPath(), bookmarks_.entries());
      // The highlights that waited for the check, or that it moved. Not a page turn: no cleaning refresh.
      const bool owed = earlyPage_.takeMarks();
      if ((owed && bookmarkMarkChanged()) ||
          ((owed || savedVerticalText_.done(currentSpineIndex)) && verticalHighlightsChanged())) {
        pagesUntilFullRefresh = std::max(pagesUntilFullRefresh, 2);
        imagePage_.cancel();  // this render draws the whole page, and queues its grays again
        requestUpdate();
      }
    }
  }
}

// Drive any in-progress incremental section build forward, off the page-turn critical path.
// No window condition: stopping once the build was BUILD_WINDOW_AHEAD pages past the reader
// left isBuilding() true for the rest of the session, so the chapter never finalized and the
// status bar kept its "~" forever. Two pages per tick, only when the render lock is free and
// the heap gate is open.
void EpubReaderActivity::stepSectionBuild() {
  RenderLock lock{RenderLock::Try{}};
  // The heap gate is re-read inside the lock: a render that won the lock race can expand
  // retained glyph buffers, invalidating a pre-lock reading.
  // Not under an open toolbar or panel: those repaint straight onto the page in the framebuffer.
  // A button is down: the next loop frames act on it first.
  if (lock.held() && !panel_.isOpen() && backgroundBuildWanted() && !ReaderUtils::buttonContactClosed()) {
    if (buildTickHeapGate()) {
      // A build step can lend the framebuffer (image probes), which hands it back white while
      // the panel still shows the page; redraw so nothing is later painted over the blank buffer.
      const uint32_t loansBefore = renderer.frameBufferLoanCount();
      const bool built = section->buildSomeMore(BACKGROUND_BUILD_PAGES_PER_TICK, BACKGROUND_BUILD_BUDGET_MS,
                                                &ReaderUtils::buttonContactClosed);
      if (renderer.frameBufferLoanCount() != loansBefore) {
        pageBufferStale = true;
        requestUpdate();
      }
      if (!built) {
        LOG_ERR("ERS", "Background section build failed");
        buildPolicy_.backgroundFailed(currentSpineIndex);
        if (!keepTextForOldPages(section->currentPage)) placeToOpen.setPage(section->currentPage);
        section.reset();
        requestChapterReload();
      } else if (section->isBuildComplete() && applyDeferredReposition()) {
        // The chapter re-paginated since the saved progress (settings changed): we now know the
        // real page count, so re-render at the remapped page. No-op for an unchanged resume.
        requestUpdate();
      } else if (section->isBuildComplete() && pendingManualTurn == 0 &&
                 (bookmarkMarkChanged() || ReaderClippings::hasPageNumberClipping(horizontalClippingPage()))) {
        // Marks that needed the final page count.
        pagesUntilFullRefresh = std::max(pagesUntilFullRefresh, 2);
        requestUpdate();
      }
    } else if (buildPolicy_.stalled(millis())) {
      LOG_INF("ERS", "Background build stalled on heap (free=%u maxAlloc=%u); suspending it", ESP.getFreeHeap(),
              ESP.getMaxAllocHeap());
      // The partial serves its pages and crossing its watermark extends it in layOutPageToShow().
      suspendSectionBuild();
      buildPolicy_.suspendedForStall();
      // Redraw with the heap back: a picture the page deferred is decoded by the warm that
      // follows a render, and nothing else would render until the next key press.
      requestUpdate();
    }
  }
}

// After a failed background build: closes the build that page turns left open, so stepRemote() can let the
// radio start.
void EpubReaderActivity::stepParkedBuild() {
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held() || !section || panel_.isOpen() || lastRenderCompleteMs == 0) return;
  const ParkedBuild build{.open = section->isBuilding(),
                          .gaveUp = buildPolicy_.backgroundFailedIn(currentSpineIndex),
                          .radioWaits = radioReleasedForBuild.load() || bleturner::holdsHeap(),
                          .turnWaiting = autoTurn.isActive() || pendingManualTurn != 0 || ReaderUtils::inputHeld() ||
                                         mappedInput.wasAnyPressed() || mappedInput.wasAnyReleased() ||
                                         section->currentPage >= static_cast<int>(section->pageCount),
                          .restingMs = static_cast<uint32_t>(millis() - lastRenderCompleteMs)};
  if (!buildPolicy_.shouldClose(build)) return;
  LOG_DBG("ERS", "Closing the parked chapter build for the Bluetooth radio");
  const int page = section->currentPage;
  // Read back: a card that filled up can leave a file without its last pages.
  const bool pageSaved =
      suspendSectionBuild() && page < static_cast<int>(section->pageCount) && section->loadPage(page);
  buildPolicy_.closed(pageSaved);
}

void EpubReaderActivity::dropSectionsKeepingPosition() {
  // The render task can still be using the section in its (multi-second) warm tail. Nests when the
  // caller already holds the lock.
  RenderLock lock(*this);
  forgetChapterFailures();
  // Already dropped: the position recorded then is still the one to restore.
  if (!chapter()) return;
  savePageOfUnfinishedLoad();
  // A page number does not survive a new layout, so two things that do go with it, in order of
  // preference: the text position, which both reading directions count the same way, and the chapter's
  // total, which scales the page when no text position can be read.
  const int page = shownPage(0);
  // chapterPageTotal(), not the pages laid out so far: while a chapter builds those end just past the
  // reader's page, and the scaled page would be the chapter's end.
  auto nextText = visibleOffsetForPage(page + 1);
  // Only a finished chapter's last built page is its last one.
  if (chapterLaidOut() && page + 1 >= builtPageCount(0)) nextText = PlaceToOpen::CHAPTER_END;
  placeToOpen.remember(page, chapterPageTotal(0), visibleOffsetForPage(page), nextText);
  section.reset();
  dropVerticalSection();
}

// Failed protected open: show the standard option dialog (wrapped message)
// instead of silently falling back to the previous screen. Exact error
// strings are set by openProtectedBook (ContentProtection.cpp).
bool EpubReaderActivity::handleLoadFailure() {
  if (loadProtectionError.empty()) return false;
  // loadBook() may have unloaded the resident fonts to give the book one clean region of heap.
  // onReaderEnter(), which puts them back, never runs for a book that did not open, and under a
  // CJK interface the dialog below needs the companion for its own text.
  sdFontSystem.ensureLoaded(renderer);
  const std::string& perr = loadProtectionError;
  // Most failures to open a protected book on this device are a fragmented heap, not the book: the
  // decryption needs blocks a long session no longer has. Reopen it on a fresh heap instead of
  // calling it unreadable. After the restart the heap is whole, so a book that still fails gets
  // the dialog below and this cannot loop. Touch boards do not restart and fall through.
  const bool expiry = perr == "access expired" || perr == "loan date unverified";
  if (!expiry && ESP.getMaxAllocHeap() < LOW_HEAP_REOPEN_BYTES) {
    LOG_INF("ERS", "Protected open failed on a low heap (maxAlloc=%u); reopening after a restart",
            ESP.getMaxAllocHeap());
    APP_STATE.openEpubPath = bookPath;
    APP_STATE.saveToFile();
    silentRestartToReader();
  }
  StrId msg = StrId::STR_DRM_PROTECTED_FILE;
  bool offerSync = false;
  if (perr == "access expired") {
    msg = StrId::STR_LOAN_EXPIRED;
  } else if (perr == "loan date unverified") {
    msg = StrId::STR_LOAN_TIME_UNVERIFIED;
    offerSync = true;
  }
  const char* options[2] = {I18N.get(offerSync ? StrId::STR_CLOCK_SYNC_NOW : StrId::STR_OK_BUTTON),
                            I18N.get(StrId::STR_OK_BUTTON)};
  loadFailurePopup.showMessage("", I18N.get(msg), options, offerSync ? 2 : 1, 0, [this, offerSync](const int index) {
    if (offerSync && index == 0) {
      beginLoanTimeSync();
      return;
    }
    finish();
  });
  requestUpdate();
  return true;  // stay alive; the popup's Back dismiss lands in loop()'s !epub finish
}

bool EpubReaderActivity::handleLoadFailureInput() {
  if (!loadFailurePopup.isActive()) return false;
  loadFailurePopup.handleInput(mappedInput, [this] { requestUpdate(); });
  return true;
}

void EpubReaderActivity::beginLoanTimeSync() {
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    LOG_ERR("ERS", "OOM: Wi-Fi selection for loan time sync");
    finish();
    return;
  }
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled || WiFi.status() != WL_CONNECTED) {
      finish();
      return;
    }
    GUI.drawPopup(renderer, tr(STR_SYNCING_TIME));
    const bool synced = trustedtime::syncNow(5000);
    WiFi.disconnect(false);
    delay(30);
    if (!synced) {
      // Reopening would hit the same unverified-time refusal: offer a retry.
      const char* options[2] = {I18N.get(StrId::STR_RETRY), I18N.get(StrId::STR_OK_BUTTON)};
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_CLOCK_SYNC_FAIL), options, 2, 0, [this](const int index) {
        if (index == 0) {
          beginLoanTimeSync();
          return;
        }
        finish();
      });
      requestUpdate();
      return;
    }
    APP_STATE.openEpubPath = bookPath;
    APP_STATE.saveToFile();
    // Reboot straight back into this book with a clean heap (no-op on touch
    // boards, which fall through to the in-place relaunch below).
    silentRestartToReader();
    activityManager.goToReader(bookPath);
  });
}

// Whether a background build tick has anything to do. No look-ahead window: this fork keeps
// ticking until the chapter finalizes, or isBuilding() stays true for the session and the page
// total never stops being an estimate. Not while the radio holds the heap, and not in a spine
// whose background build failed.
bool EpubReaderActivity::backgroundBuildWanted() const {
  return section && section->isBuilding() && !bleturner::holdsHeap() &&
         !buildPolicy_.backgroundFailedIn(currentSpineIndex);
}

void EpubReaderActivity::showBuildError(const char* message) {
  // Cleared first, so the error does not sit on top of the stale "Indexing" popup.
  renderer.clearScreen();
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawPopup(renderer, message ? message : tr(STR_INDEX_FAILED));
  autoTurn.stop();
}

bool EpubReaderActivity::openHorizontalSection() {
  const auto filepath = epub->getSpineItem(currentSpineIndex).href;
  LOG_DBG("ERS", "Loading file: %s, index: %d", filepath.c_str(), currentSpineIndex);
  glyphWarm_.openedHorizontal();
  lowHeapReadSinceMs_ = 0;
  // makeUniqueNoThrow, not bare new: with -fno-exceptions a failed new aborts the firmware
  // instead of returning null, and this allocation can land on a badly fragmented heap.
  section = makeUniqueNoThrow<Section>(epub, currentSpineIndex, renderer);
  buildPolicy_.opened();
  if (!section) {
    LOG_ERR("ERS", "OOM allocating Section");
    // Mark this spine failed so render() stops retrying the same allocation every frame --
    // the same guard the build-failure path uses to avoid an infinite indexing/error loop.
    failedSectionSpineIndex = currentSpineIndex;
    showPageLoadError();
    return false;
  }

  return true;
}

void EpubReaderActivity::settlePlaceInCache(const bool textPastPartial) {
  // Matching render params means identical pagination, so the saved page number is valid
  // as-is: consume any pending settings-change reposition. Without this, a chapter total
  // saved while the section was still building (i.e. a watermark, not the real count)
  // would remap the resume page against the finalized count and teleport the reader.
  // The page can still be numbered in the vertical layout, which has a cache of its own, so it
  // has to hold the text.
  if (textPastPartial) {
    placeToOpen.settleOn(placeToOpen.page(), /*keepText=*/true);
  } else {
    if (placeToOpen.followsText()) {
      const uint32_t text = *placeToOpen.text();
      if (section->getVisibleTextOffsetForPage(placeToOpen.buildTarget()) != text) {
        if (const auto textPage = section->getPageForVisibleTextOffset(text)) placeToOpen.setPage(*textPage);
      }
    }
    placeToOpen.forgetLayout();
  }
}

bool EpubReaderActivity::reopenOldPages(const ReaderRenderSpec& renderSpec) {
  if (!section->hasOldPages()) return false;
  section.reset();  // puts them back
  if (!openHorizontalSection() || !section->loadSectionFile(renderSpec) || section->isPartial()) return false;
  LOG_INF("ERS", "Chapter not laid out again; showing its old pages");
  if (!placeToOpen.is(PlaceToOpen::Target::Text)) settlePlaceInCache(/*textPastPartial=*/false);
  return true;
}

bool EpubReaderActivity::reopenOldVerticalPages(const ReaderRenderSpec& renderSpec) {
  if (!verticalSection->hasOldPages()) return false;
  dropVerticalSection();          // puts them back
  verticalLoad_.renderStarted();  // this render draws the chapter after all
  if (!openVerticalSection() || !verticalSection->loadSectionFile(renderSpec)) return false;
  LOG_INF("ERS", "Chapter not laid out again; showing its old pages");
  return true;
}

bool EpubReaderActivity::loadHorizontalChapter(const ReaderRenderSpec& renderSpec) {
  if (!openHorizontalSection()) return false;

  // A finalized cache serves every page as-is. A partial cache (suspended build from a
  // previous session) serves its pages instantly too, but a build must still run to lay
  // out the rest -- it re-parses from the top in the background (HTML already cached,
  // pages are deterministic) and finalizes, so the partial machinery retires itself.
  const bool cacheLoaded = section->loadSectionFile(renderSpec, /*retryDegraded=*/true);
  const bool exactText = placeToOpen.is(PlaceToOpen::Target::Text);
  // The text looked for lies past the pages of a partial cache: only a build can find its page.
  bool textPastPartial = false;
  if (cacheLoaded && section->isPartial() && placeToOpen.followsText()) {
    const auto lastStart =
        section->pageCount > 0 ? section->getVisibleTextOffsetForPage(section->pageCount - 1) : std::nullopt;
    textPastPartial = !lastStart || *placeToOpen.text() > *lastStart;
  }
  if (cacheLoaded && !exactText) settlePlaceInCache(textPastPartial);
  const bool cacheComplete = cacheLoaded && !section->isPartial();
  // Land this render by text position when one applies: an exact one from a sync always does, a saved
  // one only when the pages are laid out anew (see settlePlaceInCache()).
  const std::optional<uint32_t> textTarget = placeToOpen.followsText() ? placeToOpen.text() : std::nullopt;
  if (cacheComplete) {
    LOG_DBG("ERS", "Cache found, skipping build...");
  } else if (!buildHorizontalChapter(renderSpec, textTarget, textPastPartial)) {
    return false;
  }

  pageLinks_.loadChapterNotes(*section);
  if (const size_t notes = pageLinks_.chapterNoteCount(); notes > 0) {
    LOG_DBG("ERS", "Chapter footnotes: %u", static_cast<unsigned>(notes));
  }

  placeHorizontalPage(textTarget);
  placeToOpen.targetReached();
  return true;
}

std::optional<int> EpubReaderActivity::pageOfLink(const PagedChapter& laidOut, const std::string& id) const {
  if (const auto page = laidOut.findAnchor(id)) return page;
  // The chapter keeps no id of a <span> and only the first ids of a long list, so look in its HTML.
  const auto offset = findAnchorTextOffset(ChapterHtml::cachedPath(epub->getCachePath(), currentSpineIndex), id);
  return offset ? laidOut.getPageForVisibleTextOffset(*offset) : std::nullopt;
}

void EpubReaderActivity::placeHorizontalPage(const std::optional<uint32_t> textTarget) {
  // A page past the watermark of a still-building section is legitimate -- layOutPageToShow() lays
  // out the rest. Only a finished section can name its last page.
  section->currentPage = placeToOpen.is(PlaceToOpen::Target::LastPage) && !section->isBuilding()
                             ? std::max(0, section->pageCount - 1)
                             : placeToOpen.buildTarget();

  // The chapter re-paginated, so the page above is numbered in the old pagination. The build loop
  // stopped once this text was laid out, so resolve it now, before the first draw, and
  // forget it: applied again when the background build ends, it would undo page turns made meanwhile.
  if (textTarget.has_value()) {
    if (const auto textPage = section->getPageForSavedText(*textTarget, placeToOpen.page())) {
      section->currentPage = *textPage;
      placeToOpen.forgetLayout();
    }
  }

  if (placeToOpen.is(PlaceToOpen::Target::Link)) {
    // Resolve from the pages laid out so far and/or the on-disk map (finalized or partial).
    const char* link = placeToOpen.link().c_str();
    if (const auto page = pageOfLink(*section, placeToOpen.link())) {
      section->currentPage = *page;
      LOG_DBG("ERS", "Resolved anchor '%s' to page %d", link, *page);
    } else {
      LOG_DBG("ERS", "Anchor '%s' not found in section %d", link, currentSpineIndex);
    }
  }
  if (placeToOpen.is(PlaceToOpen::Target::Fraction)) {
    section->currentPage = placeToOpen.pageAtFraction(section->pageCount);
  }
}

bool EpubReaderActivity::buildHorizontalChapter(const ReaderRenderSpec& renderSpec,
                                                const std::optional<uint32_t> textTarget, const bool textPastPartial) {
  if (section->isPartial()) {
    LOG_DBG("ERS", "Partial cache found (%d pages), resuming build...", section->pageCount);
  } else {
    LOG_DBG("ERS", "Cache not found, building...");
  }

  // Jumps that need the final pagination or the anchor map -- explicit page jumps,
  // fragment anchors, percent jumps, and cross-setting progress repositioning -- can't
  // resolve their landing page until the whole chapter is laid out, so they take the full
  // (blocking) build with the indexing popup. Everything else -- plain forward reads, resume,
  // and explicit page jumps -- only needs a specific page, so it builds incrementally to that
  // page and finishes the rest in loop(). The settings-change reposition (PlaceToOpen::total())
  // is NOT a full-build trigger: it's deferred to applyDeferredReposition() once the real page
  // count is known, so it never blocks the first page.
  // Only a percent jump truly needs the whole chapter up front (percent -> page needs the final
  // page count). Anchor jumps (TOC / chapter select / footnotes) resolve in buildToLandingPage() --
  // the anchor is recorded as its page is laid out, so a chapter-top anchor lands on page 0
  // without indexing the whole chapter.
  const bool needsFullBuild = placeToOpen.is(PlaceToOpen::Target::Fraction);
  if (needsFullBuild) return buildWholeHorizontalChapter(renderSpec);

  const int target = placeToOpen.buildTarget();
  const bool anchorJump = placeToOpen.is(PlaceToOpen::Target::Link);

  // Landing well inside a partial: the page (or anchor, via the on-disk map) is already
  // servable, so don't restart the extension build now -- it re-lays out the WHOLE chapter
  // from page 0 (minutes of background CPU + SD writes on a giant spine), pure waste when
  // the reader never nears the watermark this session. loop() starts it lazily once the
  // reader is within partialRebuildStartMargin() pages of the watermark.
  if (section->isPartial() && !textPastPartial &&
      (anchorJump ? section->getPageForAnchor(placeToOpen.link()).has_value()
                  : target + partialRebuildStartMargin(section->pageCount) < static_cast<int>(section->pageCount))) {
    LOG_DBG("ERS", "Partial covers target %d of %d; deferring extension build", target, section->pageCount);
    return true;
  }
  return buildToLandingPage(renderSpec, textTarget, anchorJump, target);
}

bool EpubReaderActivity::buildWholeHorizontalChapter(const ReaderRenderSpec& renderSpec) {
  GUI.drawPopup(renderer, tr(STR_INDEXING));
  // The popup's own refresh is a plain FAST, so force the page that replaces it onto the HALF
  // ghost-cleanup path -- otherwise the "INDEXING" text ghosts under the rendered page.
  pagesUntilFullRefresh = 1;
  // No popup redraws while the framebuffer is lent to the build below;
  // the panel holds the popup displayed above (e-ink is persistent).
  const auto popupFn = [this]() {
    if (renderer.hasFrameBuffer()) GUI.drawPopup(renderer, tr(STR_INDEXING));
  };
  if (!makeRoomForChapterBuild()) {
    if (reopenOldPages(renderSpec)) return true;
    section.reset();
    showBuildError(tr(STR_BT_BUILD_REFUSED));
    return false;
  }
  // Lend the framebuffer's 48 KB to the blocking full build; restored
  // (white) at scope exit, and render() then redraws everything.
  GfxRenderer::FrameBufferLoan loan(renderer);
  if (!section->createSectionFile(renderSpec, popupFn)) {
    LOG_ERR("ERS", "Failed to persist page data to SD");
    loan.end();  // restore before anything draws
    if (reopenOldPages(renderSpec)) return true;
    section.reset();
    showBuildError();
    return false;
  }
  loan.end();
  return true;
}

size_t EpubReaderActivity::currentSpineBytes() const { return epub->getSpineItemSize(currentSpineIndex); }

bool EpubReaderActivity::landingBuildIsSlow(const bool anchorJump, const int target) const {
  const size_t spineBytes = currentSpineBytes();
  // Popup only when the build will actually be slow: a big spine whose HTML still needs
  // inflating (the multi-second cost), or a deep page target. A reopen with cached HTML builds
  // fast, so no popup -- that's what made an already-indexed book look like it was reindexing.
  // A partial cache that already covers the target page shows it instantly: never popup.
  const bool willInflate = !section->hasHtmlCache();
  if (anchorJump) {
    // An anchor jump's cost is bounded by the anchor's page, not `target`. An anchor already
    // in the on-disk map (partial or finalized cache) lands instantly: no popup. Otherwise it
    // lies beyond the indexed watermark and the build may lay out the whole spine to find it,
    // so gate on spine size alone -- laying out a big spine takes seconds even with cached
    // HTML. Ordinary chapter-top TOC jumps resolve on page 0 and stay popup-free.
    return !section->findAnchor(placeToOpen.link()).has_value() && spineBytes > BUILD_POPUP_BYTE_THRESHOLD;
  }
  const bool targetAvailable = target < static_cast<int>(section->pageCount);
  return !targetAvailable &&
         ((spineBytes > BUILD_POPUP_BYTE_THRESHOLD && willInflate) || target > BUILD_POPUP_PAGE_THRESHOLD);
}

bool EpubReaderActivity::buildToLandingPage(const ReaderRenderSpec& renderSpec,
                                            const std::optional<uint32_t> textTarget, const bool anchorJump,
                                            const int target) {
  // Lay out just enough to show the landing page; loop() builds the rest behind it. Show the
  // indexing popup up front only when the build will actually be slow: a large spine (its
  // whole HTML must be inflated before page 1 can lay out -- the giant single-spine case), or
  // a deep resume/jump that must lay out many pages to reach the landing page. Tiny sections
  // build in a blink and stay popup-free.
  const bool showPopup = landingBuildIsSlow(anchorJump, target);
  if (showPopup) {
    GUI.drawPopup(renderer, tr(STR_INDEXING));
    // HALF-clear the popup when the page replaces it, else "INDEXING" ghosts under the page.
    pagesUntilFullRefresh = 1;
  }
  // Mid-build popup surfacing for slow builds the predictive gates can't
  // see (image extraction/probing inside a single page, or any chunk
  // overrunning the deadline). The parser fires the callback before the
  // first image probe; buildPopupPending gates it to this blocking phase
  // so a background build in loop() can never draw over a displayed page.
  buildPopupPending = !showPopup;
  // Building can need a large single contiguous allocation (e.g. the zip inflate window) --
  // free the font decompressor's buffers (hot group + glyph slab) first to hand that
  // headroom to the build, as buildVerticalChapter() does.
  glyphWarm_.releaseAll();

  // Already in a partial: it can be shown when the build that extends the partial does not start.
  const auto pageSaved = [&]() NEEDS_RENDER_LOCK {
    if (!section->isPartial() || textTarget.has_value()) return false;
    return anchorJump ? section->getPageForAnchor(placeToOpen.link()).has_value()
                      : target < static_cast<int>(section->pageCount);
  };
  if (!makeRoomForChapterBuild()) {
    buildPopupPending = false;
    if (pageSaved() || reopenOldPages(renderSpec)) return true;
    section.reset();
    showBuildError(tr(STR_BT_BUILD_REFUSED));
    return false;
  }

  const unsigned long buildStartMs = millis();
  bool started;
  {
    // Lend the framebuffer's 48 KB to startBuild only (the spine HTML
    // inflation peak). The chunk loop below runs without it so the popup
    // can draw mid-build; background chunks never had the loan either.
    GfxRenderer::FrameBufferLoan loan(renderer);
    started = startSectionBuild(renderSpec, [this] { showBuildPopup(); });
  }
  if (!started) {
    LOG_ERR("ERS", "Failed to start section build");
    buildPopupPending = false;
    if (pageSaved()) {
      buildPolicy_.extensionStartFailed();
      return true;
    }
    if (reopenOldPages(renderSpec)) return true;
    failedSectionSpineIndex = currentSpineIndex;
    section.reset();
    showBuildError();
    return false;
  }
  while (!section->isBuildComplete() && (anchorJump               ? !section->findAnchorDuringBuild(placeToOpen.link())
                                         : textTarget.has_value() ? !section->buildReachedVisibleTextOffset(*textTarget)
                                                                  : static_cast<int>(section->pageCount) <= target)) {
    // Anchor jump: build until the anchor's page is laid out (usually page 0), checking a
    // partial's on-disk anchor map too so an already-indexed anchor resolves immediately.
    // Re-pagination: build until the content the reader was on has been laid out. Costs the
    // same parse work as the old page target did -- it is the same content -- but it stops
    // at the right place, so the landing page is known before anything is drawn.
    // Otherwise: build until the target page exists. loop() builds the rest behind it.
    if (buildPopupPending && millis() - buildStartMs >= BUILD_POPUP_DEADLINE_MS) {
      // The predictive gates guessed fast but the build blew the silent budget.
      showBuildPopup();
    }
    // The render lock is held for the whole build, so the main loop
    // cannot power the EEGO A4 panel down; left powered it fuzzes.
    if (BoardConfig::isEegoA4()) display.controllerIdle();
    const bool knownPage = !anchorJump && !textTarget.has_value();
    if (!section->buildSomeMore(knownPage ? buildStepTo(target) : SectionBuildPolicy::PAGES_PER_CHUNK)) {
      LOG_ERR("ERS", "Failed during incremental section build");
      buildPopupPending = false;
      if (reopenOldPages(renderSpec)) return true;
      failedSectionSpineIndex = currentSpineIndex;
      // The page that failed may be one behind the page to open: the next try builds only up to that page.
      buildPolicy_.openingFailed(currentSpineIndex);
      section.reset();
      showBuildError();
      return false;
    }
  }
  buildPopupPending = false;
  return true;
}

int EpubReaderActivity::buildStepTo(const int page) const {
  return buildPolicy_.pagesPerStep(currentSpineIndex, page, section->pageCount);
}

void EpubReaderActivity::giveUpLayingOutPage(const int lastReadable, const char* message) {
  buildPopupPending = false;
  // A refusal by the Bluetooth radio, the only one with a message, says nothing about the chapter.
  if (!message) buildPolicy_.backgroundFailed(currentSpineIndex);
  // Further than one page is a jump: its target stays the place to open.
  const bool turned = lastReadable >= 0 && section->currentPage == lastReadable + 1;
  const int page = turned ? lastReadable : section->currentPage;
  if (section->hasOldPages() && !section->isBuilding()) {
    // The next render shows them.
    if (!turned || !keepTextForOldPages(page)) placeToOpen.setPage(page);
    section.reset();
    dropQueuedTurns_.store(true, std::memory_order_relaxed);
    requestChapterReload();
    return;
  }
  if (section->isPartial() && page < static_cast<int>(section->pageCount)) {
    section->currentPage = page;
  } else {
    if (!turned || !keepTextForOldPages(page)) placeToOpen.setPage(page);
    section.reset();
  }
  showBuildError(message ? message : tr(STR_PAGE_LOAD_ERROR));
  // Last, so it covers the presses made while the error was drawn.
  dropQueuedTurns_.store(true, std::memory_order_relaxed);
}

bool EpubReaderActivity::layOutPageToShow(const ReaderRenderSpec& renderSpec) {
  const int lastReadable = static_cast<int>(section->pageCount) - 1;
  if (section->mayHaveMorePages() && section->currentPage >= static_cast<int>(section->pageCount) &&
      !makeRoomForChapterBuild()) {
    giveUpLayingOutPage(lastReadable, tr(STR_BT_BUILD_REFUSED));
    return false;
  }

  // Extend the build to the requested page if needed (for partials and in-progress builds).
  // This runs every render, so it covers both the first page and any forward turn that gets
  // ahead of the background builder; pages already built do no work here.
  //
  // Crossing a partial's watermark before the extension rebuild has caught up means a
  // synchronous re-layout of the chapter from its start. With cached HTML that is usually quick,
  // so the indexing popup shows only once the wait passes BUILD_POPUP_DEADLINE_MS. When no
  // background build will follow, build a window ahead so the next turns don't wait again.
  if (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    const bool noBackgroundBuild =
        buildPolicy_.givenUp(currentSpineIndex) || buildHeapBelowFloors() || bleturner::holdsHeap();
    int extendTo = section->currentPage + (noBackgroundBuild && buildPolicy_.mayLookAhead() ? BUILD_WINDOW_AHEAD : 0);
    const unsigned long extendStartMs = millis();
    bool popupArmed = false;
    while (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
      // Start a build to extend a partial toward the requested page.
      if (!section->isBuilding() && !startSectionBuild(renderSpec, [this] { showBuildPopup(); })) {
        LOG_ERR("ERS", "Failed to start partial extension build");
        giveUpLayingOutPage(lastReadable);
        return false;
      }
      // Armed after the start: the parser's size-based popup call inside startBuild stays silent.
      if (!popupArmed) {
        buildPopupPending = true;
        popupArmed = true;
      }
      while (!section->isBuildComplete() && extendTo >= static_cast<int>(section->pageCount)) {
        if (buildPopupPending && millis() - extendStartMs >= BUILD_POPUP_DEADLINE_MS) showBuildPopup();
        if (BoardConfig::isEegoA4()) display.controllerIdle();  // as in buildToLandingPage()
        if (!section->buildSomeMore(buildStepTo(extendTo))) {
          LOG_ERR("ERS", "Failed during incremental section build");
          if (extendTo > section->currentPage && section->isPartial()) {
            // The page that failed may be one of those ahead: once more, up to the page asked for.
            buildPolicy_.lookAheadFailed(currentSpineIndex);
            extendTo = section->currentPage;
            break;
          }
          giveUpLayingOutPage(lastReadable);
          return false;
        }
      }
    }
    buildPopupPending = false;
    if (buildPolicy_.takeRetry(currentSpineIndex)) {
      LOG_DBG("ERS", "Trying the rest of the chapter in the background again");
    }
  }
  // For an in-progress incremental build, make sure the page we're about to show has been laid out.
  if (section->isBuilding()) {
    // Same reasoning as the partial extension above: a catch-up of a page or two is quick and
    // stays silent, but a long one is a multi-second freeze on a blank screen and needs to say
    // what it is doing. Toggling a book between vertical and horizontal is exactly that case:
    // the two modes use different viewport heights, so the cache fails its parameter check and
    // the rebuild starts at page 0 while the reader is deep in the chapter. That path showed no
    // indexing popup at all.
    constexpr int kSilentCatchUpPages = 4;
    if (section->currentPage - static_cast<int>(section->pageCount) > kSilentCatchUpPages) {
      GUI.drawPopup(renderer, tr(STR_INDEXING));
      // The popup refreshes FAST, so force the page replacing it onto the HALF ghost-cleanup
      // path or "INDEXING" ghosts under the text.
      pagesUntilFullRefresh = 1;
    }
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
      if (BoardConfig::isEegoA4()) display.controllerIdle();
      if (!section->buildSomeMore(buildStepTo(section->currentPage))) {
        LOG_ERR("ERS", "Failed during incremental section build");
        giveUpLayingOutPage(lastReadable);
        return false;
      }
    }
  }

  // The requested page is now as built as it will get. If it still lands past the end,
  // clamp to the last real page: the UINT16_MAX "last page" sentinel from backward chapter
  // navigation, an explicit jump beyond a finished chapter, or a stale saved position.
  // Guarded on !isBuilding() because a still-building section's pageCount is only the current
  // watermark (not the final count) and has already been driven far enough by the loops above.
  if (!section->isBuilding() && section->pageCount > 0 &&
      section->currentPage >= static_cast<int>(section->pageCount)) {
    section->currentPage = section->pageCount - 1;
  }
  return true;
}

bool EpubReaderActivity::openVerticalSection() {
  LOG_DBG("ERS", "Loading vertical section, index: %d", currentSpineIndex);
  glyphWarm_.openedVertical();
  // makeUniqueNoThrow, not bare new: with -fno-exceptions a failed new aborts the firmware
  // instead of returning null, and this allocation can land on a badly fragmented heap.
  verticalSection = makeUniqueNoThrow<VerticalSection>(epub, currentSpineIndex, renderer);
  if (!verticalSection) {
    LOG_ERR("ERS", "OOM allocating VerticalSection");
    // Mark this spine failed so render() stops retrying the same allocation every frame --
    // the same guard the build-failure path uses to avoid an infinite indexing/error loop.
    failedVerticalSpineIndex = currentSpineIndex;
    showPageLoadError();
    return false;
  }
  // The layout needs the memory; the chapter's own list is read when it is needed
  // (refreshSectionFootnotesIfBuilt).
  pageLinks_.release();
  return true;
}

bool EpubReaderActivity::loadVerticalChapter(const uint16_t viewportWidth, const uint16_t viewportHeight,
                                             const bool finishedBetweenFrames, const bool reflowingInPlace) {
  if (!finishedBetweenFrames && !openVerticalSection()) return false;

  if (finishedBetweenFrames) {
    LOG_DBG("ERS", "Vertical chapter finished between frames (%u pages)", verticalSection->pageCount);
  } else if (!verticalSection->loadSectionFile(readerSpec(viewportWidth, viewportHeight),
                                               /*retryDegraded=*/true)) {
    if (!buildVerticalChapter(viewportWidth, viewportHeight, reflowingInPlace)) return false;
  } else {
    LOG_DBG("ERS", "Vertical cache found");
  }

  placeVerticalPage();
  return true;
}

bool EpubReaderActivity::buildVerticalChapter(const uint16_t viewportWidth, const uint16_t viewportHeight,
                                              const bool reflowingInPlace) {
  LOG_DBG("ERS", "Vertical cache not found, building...");
  const int landingPage = placeToOpen.buildTarget();
  // Popup up front only when the first page is known to be slow; otherwise the build loop shows
  // it after BUILD_POPUP_DEADLINE_MS. The horizontal path also checks whether the chapter text must
  // be unpacked first; this one leaves that to the deadline. A relayout in place keeps the reader's
  // page on screen until the early render replaces it, so it gets no popup.
  const bool waitsForPageCount = placeToOpen.is(PlaceToOpen::Target::Fraction);
  const bool relayout = reflowingInPlace && !waitsForPageCount && !placeToOpen.is(PlaceToOpen::Target::LastPage);
  // The "last page" sentinel of a backward chapter turn is not a deep target: most chapters are
  // short, and a long one gets the deadline popup.
  const bool deepTarget = landingPage > BUILD_POPUP_PAGE_THRESHOLD && landingPage != PlaceToOpen::LAST_PAGE;
  const bool slowFirstPage = waitsForPageCount || deepTarget || currentSpineBytes() > BUILD_POPUP_BYTE_THRESHOLD;
  buildPopupPending = !relayout;
  if (slowFirstPage) showBuildPopup();

  // Building a chapter's vertical section is the single most memory-intensive step in the
  // reader (whole-chapter text extraction + XML parsing + layout, observed on a real device
  // needing 50-100+ KB of headroom for image-heavy Japanese chapters). FontDecompressor's
  // "hot group" buffer (up to ~64KB, retained across renders for reuse -- see
  // FontDecompressor.cpp) is dead weight at this exact moment since nothing has been drawn
  // yet; free it (and the persistent glyph slab) to hand that headroom to the
  // extraction/layout step that needs it most.
  glyphWarm_.releaseAll();

  // Early first render: show the reader's page the moment it is laid out (a couple of
  // seconds in) instead of after the whole chapter builds (~17s for a 431-page book).
  // Percent jumps need the final pageCount and keep the classic wait-for-the-build
  // path. Rebuilds with saved progress carry the chapter's old page total; the remap
  // in placeVerticalPage() only moves the page when the final count actually differs (a reflow), so the
  // saved page number is an exact early target for unchanged layouts and a close
  // estimate otherwise; a saved text position replaces it with the page holding the text. A target beyond the
  // final page count (e.g. the "last page" sentinel when paging backwards) simply never fires the hook -- classic
  // path again. Seed the load with the target page BEFORE the build starts, so a page turn pressed in the first
  // seconds -- before the early-render hook has fired -- still has a valid baseline to offset from and records
  // its request, instead of being silently dropped. Percent jumps set no hook (they need the final pageCount), so
  // they have no page and mid-build turns stay inert there, matching the classic wait path.
  int earlyTarget = -1;
  if (!waitsForPageCount) {
    earlyTarget = landingPage;
    verticalSection->setEarlyRenderHook(this, &EpubReaderActivity::earlyRenderVerticalPageThunk, earlyTarget);
    verticalSection->setBuildNoticeHook(this, &EpubReaderActivity::buildNoticeThunk);
  }

  verticalLoad_.begin(earlyTarget);
  earlyPageText_.reset();
  verticalTickCount_ = 0;
  verticalTickBusyMs_ = 0;
  // Lay out only until the reader's page is on screen (the early render fires inside a
  // slice), then hand the rest to loop()'s ticks (tickVerticalBuild): between slices the
  // menu and word lookup open at once instead of after the whole chapter. A percent jump has
  // no early target and still waits here for the final page count.
  // After a size change, first lay out only the page that starts where the reader was and
  // show it; the full build below then breaks a page at the same offset, so its copy of that
  // page matches and is not drawn again. PSRAM boards only: the preview repeats the setup.
  const bool anchored = reflowingInPlace && earlyTarget >= 0 && !placeToOpen.is(PlaceToOpen::Target::LastPage) &&
                        placeToOpen.text().has_value() && HalMemory::hasPsram();
  earlyPage_.beginLoad();
  // Any other load with a saved text position: the saved page number may come from another font
  // size, so the page holding the text is the one shown.
  const bool findText = !anchored && placeToOpen.followsText();
  if (findText) {
    earlyPage_.countFrom(earlyTarget);
    verticalSection->setTargetOffset(*placeToOpen.text(), &anchorPageThunk);
  }
  if (anchored) {
    earlyPage_.countFrom(earlyTarget);
    if (!previewAnchoredPage(viewportWidth, viewportHeight)) return false;
  }
  const auto step = layOutUntilPageShown(viewportWidth, viewportHeight, earlyTarget);
  if (step == VerticalSection::BuildStep::InProgress) {
    LOG_DBG("ERS", "Page %d shown; laying out the rest of chapter %d between frames", verticalLoad_.page(),
            currentSpineIndex);
    showPendingSyncSaveError();
    return false;
  }
  const bool built = step == VerticalSection::BuildStep::Done;
  if (!built) {
    keepPageOfFailedLoad();
    if (reopenOldVerticalPages(readerSpec(viewportWidth, viewportHeight))) return true;
    verticalLoad_.stop();
    LOG_ERR("ERS", "Failed to build vertical section");
    failedVerticalSpineIndex = currentSpineIndex;
    dropVerticalSection();
    showPageLoadError();
    return false;
  }

  // Mid-build page turns moved the displayed page; the position the user READ to is
  // the truth now, not the pre-build progress restore.
  const int shown = verticalLoad_.page();
  if (shown >= 0) placeToOpen.setPage(shown);
  const int turnedTo = verticalLoad_.finishInsideRender(verticalSection->pendingPageRequest());
  // Already numbered in this pagination, as in tickVerticalBuild().
  if (turnedTo >= 0) placeToOpen.settleOn(turnedTo);
  return true;
}

bool EpubReaderActivity::previewAnchoredPage(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  verticalSection->setAnchor(*placeToOpen.text(), /*previewOnly=*/true, nullptr);
  earlyPage_.beginPreview();
  if (verticalSection->startBuild(readerSpec(viewportWidth, viewportHeight))) {
    while (verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &leavingReader) ==
               VerticalSection::BuildStep::InProgress &&
           !leavingReader()) {
    }
  }
  earlyPage_.endPreview(/*pageDrawn=*/verticalLoad_.pageDrawn());
  verticalSection->setAnchor(*placeToOpen.text(), /*previewOnly=*/false, &anchorPageThunk,
                             /*pageShown=*/verticalLoad_.pageDrawn());
  if (leavingReader()) {
    verticalLoad_.stop();
    return false;
  }
  return true;
}

VerticalSection::BuildStep EpubReaderActivity::layOutUntilPageShown(const uint16_t viewportWidth,
                                                                    const uint16_t viewportHeight,
                                                                    const int earlyTarget) {
  VerticalSection::BuildStep step = verticalSection->startBuild(readerSpec(viewportWidth, viewportHeight))
                                        ? VerticalSection::BuildStep::InProgress
                                        : VerticalSection::BuildStep::Failed;
  const uint32_t buildStartMs = millis();
  while (step == VerticalSection::BuildStep::InProgress && !(earlyTarget >= 0 && verticalLoad_.pageDrawn()) &&
         !leavingReader()) {
    if (buildPopupPending && millis() - buildStartMs >= BUILD_POPUP_DEADLINE_MS) {
      showBuildPopup();
      // Drawing it may have loaded UI glyphs into the font memory buildVerticalChapter() released.
      if (!buildPopupPending) glyphWarm_.releaseAll();
    }
    step = verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &leavingReader);
  }
  buildPopupPending = false;
  // The page after it too, briefly, so the first forward turn is served from a written page.
  const uint32_t aheadStart = millis();
  while (step == VerticalSection::BuildStep::InProgress && earlyTarget >= 0 &&
         verticalSection->pageCount < verticalLoad_.page() + 2 && millis() - aheadStart < 200 &&
         !ReaderUtils::inputHeld() && !leavingReader()) {
    step = verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &ReaderUtils::inputHeld);
  }
  return step;
}

void EpubReaderActivity::placeVerticalPage() {
  // The saved page number goes in unclamped: it is numbered in whatever layout saved it, and clamping
  // "page 204 of 213" to a shorter vertical chapter first would scale its last page instead.
  const auto& text = placeToOpen.text();
  const auto textPage = text ? verticalSection->getPageForSavedText(*text, placeToOpen.page()) : std::nullopt;
  verticalSection->currentPage = placeToOpen.pageIn(verticalSection->pageCount, textPage);

  // A contents or footnote target inside the chapter.
  if (placeToOpen.is(PlaceToOpen::Target::Link)) {
    const char* link = placeToOpen.link().c_str();
    if (const auto page = pageOfLink(*verticalSection, placeToOpen.link())) {
      LOG_DBG("ERS", "Resolved anchor '%s' to vertical page %d", link, *page);
      verticalSection->currentPage = *page;
    } else {
      LOG_DBG("ERS", "Anchor '%s' not found in vertical section %d", link, currentSpineIndex);
    }
  }
  placeToOpen.targetReached();
  placeToOpen.forgetLayout();
}

void EpubReaderActivity::placeFinishedChapter() {
  if (verticalLoad_.takeFinished()) placeVerticalPage();
}

bool EpubReaderActivity::reflowIfLayoutChanged(const ReaderRenderSpec& renderSpec) {
  // Reflow a resident section when a layout-affecting setting changed under it.
  // The reader menu is pushed on top of this activity, so editing e.g. screenMargin
  // never null-resets the section: the new margin moves the draw origin (oL/oR) but
  // the cached line layout keeps the old viewport width, so justified text overflows
  // one side until the book is reopened. Detect the change and reflow in place,
  // preserving the reading position the same way applyOrientation() does.
  bool reflowingInPlace = false;
  if (chapter() && renderSpec != sectionLayoutSpec) {
    LOG_DBG("ERS", "Layout params changed; reflowing section in place");
    reflowingInPlace = verticalSection != nullptr;
    dropSectionsKeepingPosition();
    verticalLoad_.renderStarted();  // this render draws the page again, maybe straight from the cache
    // The relayout repaints THIS page with its lines shifted under whatever the panel
    // already shows. A mid-cycle FAST erases the old glyphs with the weak DU transition
    // only, leaving the previous layout crisply superimposed (photographed on device
    // after a cache-version bump relaid the book out). Force the absolute HALF pass.
    pagesUntilFullRefresh = 1;
  }
  sectionLayoutSpec = renderSpec;
  return reflowingInPlace;
}

void EpubReaderActivity::silentIndexNextChapterIfNeeded(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  if (!epub) return;
  // Never while this chapter is still building: the silent build would fight it for the heap
  // and the RenderLock, and loop() has more of this chapter to lay out first.
  // Nor with only its first pages saved: the end of those pages is not the end of the chapter.
  const PagedChapter* const open = chapter();
  if (!open || open->mayHaveMorePages()) return;
  const auto spec = [&] { return readerSpec(viewportWidth, viewportHeight); };
  const CallRef<ReaderRenderSpec> specRef(spec);
  nextChapterBuild_.run({.epub = epub,
                         .spine = currentSpineIndex,
                         .page = open->currentPage,
                         .pageCount = open->pageCount,
                         .vertical = useVerticalText(),
                         .spec = specRef},
                        yield_, glyphWarm_);
}

bool EpubReaderActivity::applyDeferredReposition() {
  // The first pages of a chapter give no total to scale the old page number to.
  if (!placeToOpen.hasLayout() || !section || section->mayHaveMorePages()) {
    return false;
  }
  bool changed = false;
  // Re-derive the page from the saved content offset after a settings reflow.
  // Older 4/6-byte progress files retain the page-fraction fallback.
  const auto& text = placeToOpen.text();
  const int newPage = placeToOpen.rescaled(section->currentPage, section->pageCount,
                                           text ? section->getPageForVisibleTextOffset(*text) : std::nullopt);
  if (newPage != section->currentPage) {
    section->currentPage = newPage;
    changed = true;
  }
  // Repaginated: even an unmoved page NUMBER now holds shifted content, and the panel still
  // shows the old layout. A mid-cycle FAST's weak DU erase leaves that old layout crisply
  // superimposed under the new one (photographed on device); take the absolute HALF pass.
  pagesUntilFullRefresh = 1;
  placeToOpen.forgetLayout();
  return changed;
}

void EpubReaderActivity::savePageOfUnfinishedLoad() {
  if (!epub || !verticalSection || !(verticalLoad_.loading() || verticalLoad_.finished()) ||
      !verticalLoad_.pageDrawn()) {
    return;
  }
  const int page = verticalSection->currentPage;
  if (verticalLoad_.strayedTo(page)) return;  // shown only for lack of memory
  // The preview after a size change is the place already saved, and has no page number yet.
  if (showsAnchorPreview()) return;
  saveProgress(currentSpineIndex, page, verticalSection->estimatedTotalPages());
}

void EpubReaderActivity::keepPageOfFailedLoad() {
  if (verticalLoad_.pageDrawn()) keepVerticalPage(verticalLoad_.page());
}

// The next try lays the chapter out in the same way, so the page number still holds.
void EpubReaderActivity::keepVerticalPage(const int page) {
  const bool keepText = showsAnchorPreview() || verticalLoad_.strayedTo(page);
  if (keepText || !keepTextForOldPages(page)) placeToOpen.settleOn(page, keepText);
}

bool EpubReaderActivity::keepTextForOldPages(const int page) {
  const bool oldPages = section ? section->hasOldPages() : verticalSection && verticalSection->hasOldPages();
  const auto& text = section ? currentPageVisibleOffset : earlyPageText_;
  if (!oldPages || !text) return false;
  placeToOpen.remember(page, /*total=*/0, text);  // a link not reached yet stays the target
  return true;
}

bool EpubReaderActivity::showsAnchorPreview() const { return verticalLoad_.loading() && earlyPage_.previewShown(); }

void EpubReaderActivity::buildNoticeThunk(void* ctx) {
  auto* self = static_cast<EpubReaderActivity*>(ctx);
  // The framebuffer is lent away for the duration of the chapter extraction; drawing then would
  // scribble on the bytes the inflate is using. The next page boundary retries naturally if a
  // later request is made; during layout the framebuffer is available and this draws at once.
  if (!self->renderer.hasFrameBuffer()) return;
  // Asked for before the reader's page appeared, which it now has: nothing to wait for.
  if (self->verticalLoad_.pageDrawn()) return;
  GUI.drawPopup(self->renderer, tr(STR_LOADING_POPUP));
  // The page render that follows repaints the whole screen over this, and a plain FAST leaves
  // the popup's glyphs ghosting underneath; take the absolute pass.
  self->pagesUntilFullRefresh = 1;
}

void EpubReaderActivity::tickVerticalBuild() {
  if (!verticalSection || !verticalSection->isBuilding()) {
    verticalLoad_.stop();
    return;
  }
  if (verticalTickCount_ == 0) verticalTickWallStartMs_ = millis();
  const uint32_t sliceStart = millis();
  const VerticalSection::BuildStep step =
      verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &ReaderUtils::inputHeld);
  verticalTickBusyMs_ += millis() - sliceStart;
  verticalTickCount_++;
  if (step == VerticalSection::BuildStep::InProgress) return;
  LOG_DBG("ERS", "Background build: %u ticks, %u ms in slices over %u ms", static_cast<unsigned>(verticalTickCount_),
          static_cast<unsigned>(verticalTickBusyMs_), static_cast<unsigned>(millis() - verticalTickWallStartMs_));
  if (step == VerticalSection::BuildStep::Failed) {
    LOG_ERR("ERS", "Failed to build vertical section");
    // Old pages are shown by the next render.
    if (!verticalSection->hasOldPages()) failedVerticalSpineIndex = currentSpineIndex;
    keepPageOfFailedLoad();
    dropVerticalSection();
    requestChapterReload();
    return;
  }
  // As after a build that ran to the end inside render(): the page the user read to is the truth
  // now. render() places it against the final page count and keeps the
  // early-rendered page on screen without a refresh.
  // A forward turn the build had not served yet still counts: land on the page it asked for.
  const int shown = verticalLoad_.finishBetweenFrames(verticalSection->pendingPageRequest());
  if (shown >= 0) {
    // Numbered in THIS pagination already: nothing to carry across a re-pagination. The offset
    // saved when the book opened would otherwise win and undo the turns made during the build.
    // Kept only when low memory made the layout show another page than the one holding the text.
    placeToOpen.settleOn(shown, /*keepText=*/verticalLoad_.strayedTo(shown));
  }
  // Under an open toolbar or panel the page on screen is already right; render() places the finished
  // chapter when the overlay closes, so the overlay is not repainted from under the reader.
  if (!panel_.drawn()) requestUpdate();
}

void EpubReaderActivity::requestVerticalBuildNotice() {
  // Not once the reader's page is on screen: the menu opens over it without waiting for the build.
  if (verticalLoad_.pageDrawn()) return;
  withLoadingChapter([](VerticalSection& loading) { loading.requestBuildNotice(); });
}

void EpubReaderActivity::anchorPageThunk(void* ctx, const int pageIndex) {
  auto* self = static_cast<EpubReaderActivity*>(ctx);
  const auto offBy = self->earlyPage_.reachedRealPage(pageIndex);
  if (!offBy) return;
  // Everything so far counted pages from the estimate; from here they count from the real index.
  self->verticalLoad_.shiftPages(*offBy, [self](const auto& shift) NO_LOCK_CHECK {  // called at once, under the lock
    if (!self->verticalSection) return;
    const int req = self->verticalSection->pendingPageRequest();
    if (req >= 0) self->verticalSection->requestPageDuringBuild(shift(req));
  });
}
