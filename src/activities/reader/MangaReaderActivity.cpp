#include "MangaReaderActivity.h"

#include <Bitmap.h>
#include <DictIndex.h>
#include <Epub/ParserRules.h>
#include <Epub/converters/BmpToFramebufferConverter.h>
#include <Epub/converters/ImageDecoderFactory.h>
#include <Epub/converters/ImageToFramebufferDecoder.h>
#include <Epub/converters/PixelCache.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <ResidentFiles.h>
#include <Utf8.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <ctime>
#include <iterator>
#include <utility>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "EpubReaderTranslationActivity.h"
#include "EpubReaderWordLookupActivity.h"
#include "HapticFeedback.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "QrDisplayActivity.h"
#include "ReaderUtils.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "WordSelectionScan.h"
#include "activities/settings/ReaderSettingsActivity.h"
#include "components/SyncedPositionPrompt.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookDictionary.h"
#include "util/BookmarkUtil.h"
#include "util/CjkScript.h"
#include "util/ProgressFile.h"
#include "util/RemoteProgress.h"
#include "util/ScreenshotUtil.h"

namespace {
// Idle-dwell gates (ms since the last render) before speculative pixel-cache prefetch. The
// next-page / next-panel warms wait the full dwell so rapid flipping doesn't queue a blocking
// decode between presses. The first panel of a paneled page uses a shorter dwell and is warmed
// *first* (ahead of the next-page cache): zooming in is the likely next action there, and its cold
// JPEG decode is the slowest step of the full-page -> panel transition, so getting it cached even
// after a brief pause is what makes that transition feel instant.
constexpr unsigned long PREFETCH_DWELL_MS = 400;
constexpr unsigned long FIRST_PANEL_PREFETCH_DWELL_MS = 150;
}  // namespace

namespace {
// Script of the comic, for the companion font and dictionary folder. Folders converted before
// convert_manga.py recorded a language, or from a source without one, are Japanese manga.
CjkScript mangaScript(const manga::MangaBook* book) {
  const CjkScript script = book ? cjk::scriptForLanguage(book->getLanguage()) : CjkScript::None;
  return script == CjkScript::None ? CjkScript::Japanese : script;
}
}  // namespace

bool MangaReaderActivity::loadBook() {
  book = makeUniqueNoThrow<manga::MangaBook>(bookPath);
  if (!book) {
    LOG_ERR("MRA", "Failed to allocate MangaBook");
    return false;
  }
  if (!book->load()) {
    LOG_ERR("MRA", "Failed to load manga: %s", book->getFolder().c_str());
    book.reset();
    return false;
  }
  // The converted dictionary lives in a per-language folder; pick the comic's before the first
  // DictIndex::isAvailable() decides whether Word Lookup is offered.
  selectBookDictionary(cjk::dictFolderFor(book->getLanguage(), mangaScript(book.get())), /*recover=*/true);
  return true;
}

// Author from meta.bin; failing that, whatever recents already has for the book.
std::string MangaReaderActivity::getBookAuthor() const {
  if (!book) return {};
  std::string author = book->getAuthor();
  if (!author.empty()) return author;
  const auto& books = RECENT_BOOKS.getBooks();
  const auto r = std::find_if(books.begin(), books.end(), [this](const auto& b) { return b.path == bookPath; });
  return r != books.end() ? r->author : std::string();
}

void MangaReaderActivity::onReaderEnter() {
  // Press-driven entry leaves a release pending; release/touch-driven entry does not.
  ignoreNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);

  // Which layout this book's panel crops use. Newer conversions put them in a subfolder so the
  // book folder holds only page images: MangaBook::scanImages() walks every entry on open, and on
  // device that ran 6499ms for 2396 entries of which 219 were pages and 974 were crops. Probed
  // once per book, never per page -- an SD open is ~85ms here. The flat layout stays supported
  // indefinitely; re-converting is an optimisation the reader may take, not a requirement.
  {
    std::string subdir = book->getFolder();
    if (subdir.empty() || subdir.back() != '/') subdir += '/';
    subdir += PANEL_CROP_SUBDIR;
    panelCropsInSubdir = Storage.exists(subdir.c_str());
    LOG_DBG("MRA", "Panel crops: %s layout", panelCropsInSubdir ? "subfolder" : "flat (legacy)");
  }
  // Do not base this on the current page: cover/splash records normally have no crop because the
  // full-page image is already the best presentation. panels.idx is in memory after MangaBook::load(),
  // so this remains a one-time, no-SD-scan capability check for the whole book.
  bookHasPanelCropCapability = book->hasPanelCropCapability();

  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
  // Base screen dims for the prefetch worker's geometry math -- captured here, the one moment
  // that is single-threaded by construction (no render has been requested yet). See the header.
  captureBaseScreen();
  // The first render streams page and panel .2bp caches into this folder, before anything else
  // has created it.
  Storage.mkdir(book->getCachePath().c_str());
  // Smart sync moves to another device's position without asking, before the saved one is read.
  if (KOREADER_STORE.getSyncBehavior() == KOReaderSyncBehavior::SMART) writeSyncedPosition();
  loadProgress();
  loadCachedBookmarks();

  prefetchWorker.start();

  loadCurrentPagePanels();
  openedPanel = currentPanel;
}

void MangaReaderActivity::onReaderExit() {
  // The base's exit steps before this one may not free what the worker reads (book, panels, cache
  // paths) nor wait on it.
  // Join the prefetch worker before any teardown below.
  prefetchWorker.stop();

  dropLookupPrescan();
  saveProgress();
  panels.clear();
  book.reset();
}

void MangaReaderActivity::loadCurrentPagePanels() {
  // render() runs on the dedicated render task and reads `panels`/`panelDims` under RenderLock.
  // Do the slow SD work (panel index load, crop probe) into locals WITHOUT the lock -- holding
  // it across SD I/O would stall the render task -- then publish everything in one short locked
  // swap so the render task never observes a half-cleared or reallocating vector.
  std::vector<manga::Panel> loadedPanels;
  bool loaded = false;
  if (book && currentPage < book->getPageCount()) {
    loaded = book->loadPagePanels(currentPage, loadedPanels);
  }
  // Probe once per page what the input handler and panel renders need on every press: whether
  // real crop files exist (full-page panels like covers have none), which format they use
  // (converter writes .jpg normally or .bmp with --mono; uniform per book), and -- for BMP -- whether
  // they're 1-bit monochrome (single-BW-wave fast path). Per-panel dimension slots are filled
  // lazily by prefetch or first render.
  bool hasCrops = false;
  bool cropsBmp = false;
  bool panelsBw = false;
  int firstCrop = -1;
  PanelCropDims firstPanelDims;
  if (!loadedPanels.empty() && book) {
    // Do not assume panel 0 has a file. Older converters skipped a redundant crop when a
    // detected panel covered the whole page, while later panels on that same page can still
    // have real crops. Stop at the first hit so the normal case remains one/two exists calls.
    for (size_t i = 0; i < loadedPanels.size(); i++) {
      const std::string bmp = panelCropPathExt(static_cast<int>(i), ".bmp");
      if (Storage.exists(bmp.c_str())) {
        hasCrops = true;
        cropsBmp = true;
        firstCrop = static_cast<int>(i);
        BmpToFramebufferConverter::Metadata metadata;
        if (BmpToFramebufferConverter::getMetadataStatic(bmp, metadata)) {
          panelsBw = metadata.monochrome;
          firstPanelDims = {metadata.dimensions.width, metadata.dimensions.height};
        }
        break;
      }
      if (Storage.exists(panelCropPathExt(static_cast<int>(i), ".jpg").c_str())) {
        hasCrops = true;
        firstCrop = static_cast<int>(i);
        break;
      }
    }
  }
  // A 1-bit BMP full page renders BW-only (single wave, no gray planes); probe it once here
  // (cheap header read) so renderFullPage can pick the fast path. Only .bmp pages can be
  // monochrome -- jpg/png always go the grayscale route.
  bool bwOnly = false;
  bool hasPageImage = false;
  ImageDimensions bmpDims{0, 0};
  if (book) {
    const std::string pageImg = book->getPageImagePath(currentPage);
    hasPageImage = !pageImg.empty();
    if (FsHelpers::hasBmpExtension(pageImg)) {
      BmpToFramebufferConverter::Metadata metadata;
      if (BmpToFramebufferConverter::getMetadataStatic(pageImg, metadata)) {
        bwOnly = metadata.monochrome;
        bmpDims = metadata.dimensions;
      }
    }
  }
  // Arm the first-panel prefetch for this page only when panel-zoom has been used in this book
  // -- full-page-only reading must not pay speculative decodes and cache writes.
  const bool armFirst = panelPrefetchArmed && hasCrops;
  {
    RenderLock lock;  // callers are all loop/onEnter/result-handler context -- never already held
    // Invalidate any in-flight prefetch-worker job: its results were computed against the OLD
    // page's panels/panelDims and must be dropped by applyPrefetchResult's generation check.
    // Bumped inside the same locked section as the panelDims swap so a job can never observe
    // the new vector with the old generation.
    pageGeneration++;
    panels = std::move(loadedPanels);
    panelsPage = currentPage;
    panelsLoaded = loaded;
    pageHasPanelCrops = hasCrops;
    firstPanelWithCrop = firstCrop;
    currentPageHasImage = hasPageImage;
    currentPageBwOnly = bwOnly;
    currentPageBmpWidth = bmpDims.width;
    currentPageBmpHeight = bmpDims.height;
    panelCropIsBmp = cropsBmp;
    panelsBwOnly = panelsBw;
    panelDims.assign(panels.size(), {});
    if (firstPanelWithCrop >= 0 && firstPanelWithCrop < static_cast<int>(panelDims.size()) && firstPanelDims.w > 0 &&
        firstPanelDims.h > 0) {
      panelDims[firstPanelWithCrop] = firstPanelDims;
    }
    firstPanelPrefetched = !armFirst;
    nextPanelPrefetched = true;
    // A panels-only conversion has no full-page overview to render. Enter its first available
    // crop automatically, including after restoring progress or changing pages.
    if ((!currentPageHasImage || panelsOnlyMode) && firstPanelWithCrop >= 0) {
      currentPanel = firstPanelWithCrop;
      viewMode = ViewMode::PanelZoom;
    }
  }
}

std::string MangaReaderActivity::panelCropPath(const int panelIdx) const {
  return panelCropPathExt(panelIdx, panelCropIsBmp ? ".bmp" : ".jpg");
}

std::string MangaReaderActivity::panelCropPathExt(const int panelIdx, const char* ext) const {
  char cropName[64];
  snprintf(cropName, sizeof(cropName), "p%u_%d%s", static_cast<unsigned>(currentPage), panelIdx, ext);
  std::string path = book->getFolder();
  if (path.empty() || path.back() != '/') path += '/';  // path.back() on an empty string is UB
  if (panelCropsInSubdir) {
    path += PANEL_CROP_SUBDIR;
    path += '/';
  }
  path += cropName;
  return path;
}

bool MangaReaderActivity::nextPanel() {
  // Leaving the current panel: cancel any deferred gray upgrade queued/elapsed for it so a stale
  // dwell can't run the gray pass against the panel we're stepping to before it has rendered BW.
  panelGrayPending = false;
  panelGrayUpgrade = false;

  if (panels.empty()) {
    return nextPage();
  }

  if (currentPanel < 0) {
    currentPanel = firstPanelWithCrop;
    viewMode = ViewMode::PanelZoom;
    requestUpdate();
    return true;
  } else if (currentPanel < static_cast<int>(panels.size()) - 1) {
    currentPanel++;
    requestUpdate();
    return true;
  }

  // Normal mode shows every page overview before its crops. Panels Only (and conversions that
  // physically omit full pages) stays in crops continuously across the page boundary.
  return nextPage(panelsOnlyMode || !currentPageHasImage);
}

void MangaReaderActivity::prevPanel() {
  // See nextPanel(): cancel a deferred gray upgrade queued for the panel we're leaving.
  panelGrayPending = false;
  panelGrayUpgrade = false;

  if (currentPanel > firstPanelWithCrop) {
    currentPanel--;
    requestUpdate();
  } else if (!panelsOnlyMode && currentPageHasImage) {
    // Reverse of normal mode's full-page -> panels sequence.
    currentPanel = -1;
    viewMode = ViewMode::FullPage;
    requestUpdate();
  } else {
    // Panels Only must land on the previous page's LAST real crop, not its full-page overview or
    // first crop. prevPage(true) uses the full page only when that page has no crop at all.
    prevPage(true);
  }
}

int MangaReaderActivity::findPanelWithCrop(const int start, const int step) const {
  if (step == 0 || panels.empty()) return -1;
  for (int i = start; i >= 0 && i < static_cast<int>(panels.size()); i += step) {
    if (Storage.exists(panelCropPath(i).c_str())) return i;
  }
  return -1;
}

bool MangaReaderActivity::nextPage(const bool keepPanelMode) {
  if (!book) return true;
  if (currentPage + 1 < book->getPageCount()) {
    currentPage++;
    currentPanel = -1;
    viewMode = ViewMode::FullPage;
    loadCurrentPagePanels();
    if ((keepPanelMode || panelsOnlyMode) && pageHasPanelCrops) {
      currentPanel = firstPanelWithCrop;
      viewMode = ViewMode::PanelZoom;
    }
    // In Panels Only a page with no detected crops still matters (cover, splash page, failed
    // detection): leave FullPage selected as the fallback, then resume crops on the next page.
    requestUpdate();
  } else if (currentPage < book->getPageCount()) {
    {
      RenderLock lock;  // a redraw of the last page still reports that page
      currentPage = book->getPageCount();
      currentPanel = -1;
      viewMode = ViewMode::FullPage;
    }
    autoTurn.stop();
    if (endOfBookTakenOver()) return false;
    requestUpdate();
  }
  return true;
}

void MangaReaderActivity::prevPage(const bool keepPanelMode) {
  if (!book) return;
  if (currentPage > 0) {
    currentPage--;
    currentPanel = -1;
    viewMode = ViewMode::FullPage;
    loadCurrentPagePanels();
    if ((keepPanelMode || panelsOnlyMode) && pageHasPanelCrops) {
      const int lastCrop = findPanelWithCrop(static_cast<int>(panels.size()) - 1, -1);
      if (lastCrop >= 0) {
        currentPanel = lastCrop;
        viewMode = ViewMode::PanelZoom;
      }
    }
    // No crop: FullPage remains the intentional fallback in both navigation directions.
    requestUpdate();
  }
}

void MangaReaderActivity::goToPage(const uint32_t page) {
  currentPage = page;
  currentPanel = -1;
  viewMode = ViewMode::FullPage;
  loadCurrentPagePanels();
}

void MangaReaderActivity::onReturnFromEndOfBook() { goToPage(pageCount() > 0 ? pageCount() - 1 : 0); }

bool MangaReaderActivity::renderMangaEndOfBook() {
  if (!isAtEndOfBook()) return false;
  displayedRotated_ = false;  // this screen is drawn in the base orientation, whatever preceded it
  displayedMap_.valid = false;
  return renderEndOfBook("MRA");
}

// What the touch screen asks for this tick.
struct MangaReaderActivity::PageTouch {
  ReaderUtils::TouchPageTurn turn{};
  bool menu = false;
  tap_zones::Action zone = tap_zones::Action::None;
  // A hold on a word: the view's text and the character under the finger, -1 without one.
  std::string holdText;
  int holdGlyph = -1;
};

void MangaReaderActivity::openRequestedPanel() {
  const MenuPanel panel = panelAfterRender.exchange(MenuPanel::None, std::memory_order_relaxed);
  if (panel == MenuPanel::WordLookup) {
    launchWordLookupCurrentView();
    return;
  }
  auto translation = makeUniqueNoThrow<EpubReaderTranslationActivity>(
      renderer, mappedInput, std::move(pendingTranslationSource), std::move(pendingTranslation));
  if (!translation) return showLowMemory();
  translation->setPageTurnReversed(SETTINGS.reversePageTurn != 0);
  startActivityForResult(std::move(translation), [this](const ActivityResult&) { requestUpdate(); });
}

MangaReaderActivity::PageTouch MangaReaderActivity::readPageTouch() {
  // Resolve touch in the orientation the page is actually displayed in. A page or
  // panel whose aspect does not match the screen is drawn rotated, and the render
  // path restores the base orientation before returning -- so without this the
  // zones follow the Reading Orientation setting no matter which way the content
  // is on screen, and the tap zones land on the wrong edges of a rotated page.
  // Both the tap point (tapToLogical) and the screen dims come from the renderer's
  // current orientation, so setting it around the read gives a consistent frame.
  //
  // Under a Try lock, because render() runs on its own task: flipping the renderer's orientation
  // while a frame is in flight would tear it, and displayedRotated_ is written by that same task.
  // Taking the lock makes both safe, and taking it non-blocking keeps the input loop off the
  // render's critical path -- on a miss this tick simply resolves in the base orientation.
  PageTouch touch;
  {
    RenderLock touchLock{RenderLock::Try{}};
    const bool rotateTouch = touchLock.held() && displayedRotated_;
    auto baseOrientation = GfxRenderer::Orientation::Portrait;
    if (rotateTouch) {
      // Read inside the lock too: the render task writes this field while it draws a rotated
      // page, so reading it unguarded would be a race in its own right.
      baseOrientation = renderer.getOrientation();
      renderer.setOrientation(static_cast<GfxRenderer::Orientation>((baseOrientation + 3) % 4));
    }
    // A hold on a speech bubble looks up the word under the finger. Read in the drawn frame like
    // the zones, and first: a hold never also reads as the tap those handle. Only under the lock,
    // since displayedMap_ is the render task's -- a miss simply leaves the hold for the next tick.
    int holdX = 0;
    int holdY = 0;
    if (touchLock.held() && mappedInput.hasTouch() && DictIndex::isAvailable() &&
        mappedInput.wasScreenLongPress(holdX, holdY) && !holdTarget(holdX, holdY, touch.holdText, touch.holdGlyph)) {
      touch.holdGlyph = -1;
    }
    touch.turn = ReaderUtils::detectTouchPageTurn(renderer, mappedInput, false, SETTINGS.reversePageTurn != 0);
    touch.menu = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
    touch.zone = ReaderUtils::tappedZoneAction(renderer, mappedInput, /*rtlBook=*/false);
    if (rotateTouch) {
      renderer.setOrientation(baseOrientation);
    }
  }
  return touch;
}

void MangaReaderActivity::stepAutoPageTurn(const bool touchMenu) {
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
      mappedInput.wasReleased(MappedInputManager::Button::Back) || touchMenu) {
    autoTurn.stop();
    requestUpdate();
    return;
  }
  if (RenderLock::peek()) {
    autoTurn.noteTurn();
    return;
  }
  if (autoTurn.due()) {
    notePageTurn(true, viewMode == ViewMode::PanelZoom ? nextPanel() : nextPage());
    autoTurn.noteTurn();
  }
}

bool MangaReaderActivity::handleBackButton() {
  if (mappedInput.isPressed(MappedInputManager::Button::Back) && mappedInput.getHeldTime() >= ReaderUtils::GO_HOME_MS) {
    activityManager.goToFileBrowser(book ? book->getFolder() : "");
    return true;
  }

  // The reading surface ignores the left-edge Back swipe, as ReaderUtils::handleBackNavigation
  // does for the other readers: in swipe mode it turns the page.
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && !mappedInput.wasBackGesture() &&
      mappedInput.getHeldTime() < ReaderUtils::GO_HOME_MS) {
    stepBack();
    return true;
  }
  return false;
}

void MangaReaderActivity::stepBack() {
  if (viewMode == ViewMode::PanelZoom && currentPageHasImage && !panelsOnlyMode) {
    currentPanel = -1;
    viewMode = ViewMode::FullPage;
    requestUpdate();
  } else {
    onGoHome();
  }
}

#if FREEINK_CAP_TOUCH
bool MangaReaderActivity::onTapZoneAction(const tap_zones::Action action) {
  if (action == tap_zones::Action::FontSettings) return false;  // manga has no text settings
  if (action != tap_zones::Action::FullRefresh && autoTurn.isActive()) {
    autoTurn.stop();
    requestUpdate();
  }
  if (action != tap_zones::Action::Back) return PagedReaderActivity::onTapZoneAction(action);
  stepBack();
  return true;
}
#endif

void MangaReaderActivity::warmNextCache() {
  // After a dwell, warm the pixel cache the user is most likely to need next so the
  // render hits it instead of a fresh JPEG decode. Dwell gates and ordering rationale live with
  // the PREFETCH_DWELL_MS / FIRST_PANEL_PREFETCH_DWELL_MS constants above. In short: on a paneled
  // full page warm the first panel first (shorter dwell), then the next page; pages without crops
  // go straight to the next page; inside panel-zoom warm the next panel.
  if (viewMode == ViewMode::FullPage) {
    const unsigned long dwell = millis() - fullPageRenderedMs;
    if (pageHasPanelCrops && !firstPanelPrefetched && dwell > FIRST_PANEL_PREFETCH_DWELL_MS) {
      prefetchPanelCache(firstPanelWithCrop);
    } else if (!nextPagePrefetched && dwell > PREFETCH_DWELL_MS) {
      prefetchNextPageCache();
    }
  } else if (viewMode == ViewMode::PanelZoom && (millis() - panelRenderedMs) > PREFETCH_DWELL_MS) {
    if (panelGrayPending) {
      // Dwelled on a panel still showing the fast BW-only image: upgrade it to full 4-level gray.
      // Clear panelGrayPending as we hand off so this issues requestUpdate() exactly once per
      // dwell instead of every idle tick until the render task starts the upgrade. Takes priority
      // over the speculative next-panel prefetch below -- this is the panel the reader is actually
      // looking at. (Shares the PREFETCH_DWELL_MS gate; tunable.)
      panelGrayPending = false;
      panelGrayUpgrade = true;
      requestUpdate();
    } else if (!nextPanelPrefetched) {
      prefetchPanelCache(currentPanel + 1);
    }
  }
}

void MangaReaderActivity::readerLoop() {
  // Publish any finished prefetch-worker result (panelDims slot + done flags) under the loop
  // task's normal locking rules. Runs before everything else so a completed warm is visible to
  // this very tick's input handling, and so the single job slot frees up for the next post.
  applyPrefetchResult();

  if (panelPageReady.exchange(false, std::memory_order_acquire)) {
    openRequestedPanel();
    return;
  }

  clearEndOfBookOptionsIfNeeded();
  if (handleEndOfBookMenu()) return;

  // Same touch contract as the other readers. Read once per tick, before any early return can swallow the gesture.
  PageTouch touch = readPageTouch();

  if (touch.holdGlyph >= 0) {
    haptic_feedback::touchAction(/*longPress=*/true);
    launchWordLookupAt(std::move(touch.holdText), touch.holdGlyph);
    return;
  }

  if (wordSelect_ && handleWordSelectInput()) return;

  if (bookmarks.expireMessage(ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS)) requestUpdate();

#if FREEINK_CAP_TOUCH
  if (handleTapZone(touch.zone)) return;
#endif

  if (autoTurn.isActive()) {
    stepAutoPageTurn(touch.menu);
    return;
  }

  // Handle short power button press for word lookup (mirrors the EPUB reader's shortcut).
  // Skipped when Down is also released so the screenshot combo doesn't trigger it.
  if (mappedInput.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::WORD_LOOKUP) ||
      ReaderUtils::wordLookupSideToggle(mappedInput)) {
    launchWordLookupCurrentView();
    return;
  }

  if (handleBackButton()) return;

  if (handleMenuInput(touch.menu)) return;

  // Resolve against the reader's OWN orientation, not the live one: a panel whose aspect does not
  // match the screen is displayed rotated 90 degrees, and that rotation stays applied while the
  // panel is on screen. Following it inverted the front pair, so the same press stepped forward on
  // an upright panel and back on a rotated one -- observed on device as walking backwards through
  // a page's panels (orient flipping 0 <-> 3 between presses, the front pair swapping with it).
  //
  // With the toggle on, the left button advances -- into the panels and on through the pages --
  // and the right button goes back, matching how manga is read.
  const bool reversedTurn = SETTINGS.reversePageTurn != 0;
  auto [prevTriggered, nextTriggered, fromTilt] =
      ReaderUtils::detectPageTurnForOrientation(mappedInput, reversedTurn, SETTINGS.orientation);
  prevTriggered = prevTriggered || touch.turn.prev;
  nextTriggered = nextTriggered || touch.turn.next;
  if (!prevTriggered && !nextTriggered) {
    warmNextCache();
    stepLookupPrescan();
    return;
  }

  if (handleEndOfBookPageTurn(prevTriggered, nextTriggered)) return;

  // Long-Press Button Behavior "Chapter Skip": a held turn skips 10 pages, as in XTC.
  const bool touchTurn = touch.turn.prev || touch.turn.next;
  const unsigned long heldMs = touchTurn ? touch.turn.heldMs : mappedInput.getHeldTime();
  const bool skipHeld =
      !fromTilt && SETTINGS.longPressButtonBehavior == SETTINGS.CHAPTER_SKIP && heldMs >= ReaderUtils::SKIP_HOLD_MS;

  const bool forward = !prevTriggered;
  const bool moved = skipHeld ? skipPages(forward ? 1 : -1) : pageTurn(forward);
  // A panel step is reading, the same as a page turn; a skip is navigation.
  notePageTurn(!skipHeld && forward, moved);
  if (moved && touchTurn) haptic_feedback::touchAction(skipHeld);
}

bool MangaReaderActivity::skipPages(const int amount) {
  // A skip back on the first page can still leave a panel.
  const int panelBefore = currentPanel;
  autoTurn.noteTurn();
  const bool moved = PagedReaderActivity::skipPages(amount);
  return moved || currentPanel != panelBefore;
}

bool MangaReaderActivity::stepPage(const bool forward) {
  // To tell a step that happened from one that was refused (Previous on the first page).
  const uint32_t pageBefore = currentPage;
  const int panelBefore = currentPanel;
  const ViewMode modeBefore = viewMode;
  autoTurn.noteTurn();  // a remote can turn while auto page turn runs

  if (viewMode == ViewMode::PanelZoom) {
    if (forward) {
      if (!nextPanel()) return false;
    } else {
      prevPanel();
    }
  } else if (!forward) {
    prevPage();
  } else if (pageHasPanelCrops) {
    // Only enter panel-zoom if a real crop file exists: full-page panels (cover, splash pages) have
    // none and would show the same full image again. Probed once per page in loadCurrentPagePanels().
    // Clear any deferred gray flags left over from a prior panel-zoom session (see nextPanel()), so
    // the first panel renders BW then defers rather than being upgraded before its BW pass runs.
    panelGrayPending = false;
    panelGrayUpgrade = false;
    currentPanel = firstPanelWithCrop;
    viewMode = ViewMode::PanelZoom;
    requestUpdate();
  } else {
    if (!nextPage()) return false;
  }
  return currentPage != pageBefore || currentPanel != panelBefore || viewMode != modeBefore;
}

int MangaReaderActivity::getProgressBasisPoints() const {
  if (!book || book->getPageCount() == 0) return 0;
  if (currentPage >= book->getPageCount()) return 10000;
  return static_cast<int>(static_cast<uint64_t>(currentPage) * 10000 / book->getPageCount());
}

// The page counts as a whole, whether it was read as a full page or panel by panel. A page whose text was not
// recognised when the volume was converted has none.
TextPosition MangaReaderActivity::textPosition() const {
  TextPosition at;
  at.file = static_cast<int>(isAtEndOfBook() ? currentPage : panelsPage);
  if (isAtEndOfBook()) return at;
  at.offset = 0;
  at.wholeFile = true;
  for (const auto& panel : panels) {
    for (const auto& block : panel.textBlocks) {
      at.fileChars += parser_rules::countText(block.text.data(), block.text.size()).readable;
    }
  }
  at.fileVisibleChars = at.fileChars;
  return at;
}

void MangaReaderActivity::render(RenderLock&&) {
  if (!book) return;
  renderActive_ = true;
  struct RenderActiveReset {
    std::atomic<bool>& flag;
    ~RenderActiveReset() { flag = false; }
  } renderActiveReset{renderActive_};

  if (outlineOnlyUpdate_) {
    outlineOnlyUpdate_ = false;
    if (updateOutlineInPlace()) return;
  }
  // Any other render repaints the screen; a page render re-arms both in drawWordOutline().
  pageInFramebuffer_ = false;
  drawnOutline_.clear();

  if (renderMangaEndOfBook()) return;

  switch (viewMode) {
    case ViewMode::FullPage:
      renderFullPage();
      break;
    case ViewMode::PanelZoom:
      renderPanelZoom();
      break;
  }

  saveProgress();
  markPageRendered();

  if (panelAfterRender.load(std::memory_order_relaxed) != MenuPanel::None) {
    panelPageReady.store(true, std::memory_order_release);
  }

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }

  if (bookmarks.messageVisible()) {
    const bool bwOnly = viewMode == ViewMode::PanelZoom ? panelsBwOnly : currentPageBwOnly;
    ReaderUtils::drawPopupOverPage(renderer, I18N.get(bookmarks.messageText()), !bwOnly);
  }
}

FullPageGeom MangaReaderActivity::adoptFullPageGeom(FullPageGeom g) {
  g.savedOrientation = renderer.getOrientation();
  if (g.rotated) {
    renderer.setOrientation(static_cast<GfxRenderer::Orientation>((g.savedOrientation + 3) % 4));
  }
  return g;
}

FullPageGeom MangaReaderActivity::applyFullPageGeometry(const int imgWidth, const int imgHeight) {
  return adoptFullPageGeom(
      computeFullPageGeom(imgWidth, imgHeight, renderer.getScreenWidth(), renderer.getScreenHeight()));
}

bool MangaReaderActivity::fullPageGeomFromCache(const PixelCacheIO::Reader& cache, FullPageGeom& out) {
  if (!cache.isOpen()) return false;
  const int cw = cache.width(), ch = cache.height();
  FullPageGeom g;
  if (!fullPageGeomFromCachedSize(cw, ch, renderer.getScreenWidth(), renderer.getScreenHeight(), g)) return false;

  LOG_DBG("MANGA", "Geometry from cache header: %dx%d at %d,%d (rot %d) -- source header not read", cw, ch, g.x, g.y,
          (int)g.rotated);
  out = adoptFullPageGeom(g);
  return true;
}

namespace {
void showPageLoadError(GfxRenderer& renderer) {
  renderer.drawCenteredText(UI_12_FONT_ID, renderer.getScreenHeight() / 2, tr(STR_PAGE_LOAD_ERROR), true);
  renderer.displayBuffer();
}

// A line of small text on a white box in a bottom corner of the screen.
void drawCornerLabel(GfxRenderer& renderer, const char* text, const int screenW, const int screenH,
                     const bool rightCorner) {
  const int width = renderer.getTextWidth(SMALL_FONT_ID, text);
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const int x = rightCorner ? screenW - width - 4 : 4;
  const int y = screenH - lineHeight - 2;
  renderer.fillRect(x - 2, y - 1, width + 4, lineHeight + 2, false);
  renderer.drawText(SMALL_FONT_ID, x, y, text, true);
}
}  // namespace

// A page or panel crop as both render functions draw it: from its pixel cache when that is warm,
// else by decoding the source file. Borrows everything from the render function that fills it in.
struct MangaReaderActivity::CachedImage {
  const std::string& path;
  ImageToFramebufferDecoder& decoder;
  const RenderConfig& config;  // position, and the cache path (empty when the format has no cache)
  PixelCacheIO::Reader& cache;
  int width;  // size on screen
  int height;

  // The black-and-white pass. A cold image leaves the cache open for the gray passes.
  void drawBase(GfxRenderer& renderer) const {
    if (cache.render(renderer, config.x, config.y, width, height)) return;
    // The decode also streams the cache to disk. Open it afterwards so the two grayscale passes
    // read pixels instead of decoding the JPEG twice more. Any handle from a failed read is stale
    // by now (the decode just rewrote the file), hence the close first.
    cache.close();
    decoder.decodeToFramebuffer(path, renderer, config);
    if (!config.cachePath.empty()) cache.open(config.cachePath);
  }

  // Both gray planes over the stored black-and-white buffer, which this restores. Decodes again
  // only when the cache could not be written (e.g. under memory pressure) or the format has none.
  void drawGrayPlanes(GfxRenderer& renderer) const {
    auto drawPlane = [&](GfxRenderer::RenderMode) {
      if (!cache.render(renderer, config.x, config.y, width, height)) {
        decoder.decodeToFramebuffer(path, renderer, config);
      }
      return true;
    };
    renderer.drawGrayPlanes(drawPlane, 0x00);
    renderer.restoreBwBuffer();
  }
};

bool MangaReaderActivity::resolveFullPageGeom(const std::string& imgPath, const ImageToFramebufferDecoder& decoder,
                                              const PixelCacheIO::Reader& cache, FullPageGeom& out) {
  // A warm cache (a revisited page, or the next page warmed by the idle prefetch) already knows
  // the on-screen size, so the source image never has to be opened for its dimensions -- that
  // probe is an SD open plus a JPEG marker walk, ~86ms of every page turn. Falls through
  // to the probe whenever the cache can't prove its geometry (see fullPageGeomFromCachedSize).
  if (fullPageGeomFromCache(cache, out)) return true;
  ImageDimensions dims = {static_cast<int16_t>(currentPageBmpWidth), static_cast<int16_t>(currentPageBmpHeight)};
  if ((dims.width <= 0 || dims.height <= 0) &&
      (!decoder.getDimensions(imgPath, dims) || dims.width <= 0 || dims.height <= 0)) {
    return false;
  }
  out = applyFullPageGeometry(dims.width, dims.height);
  return true;
}

bool MangaReaderActivity::showFullPageInGray(const CachedImage& image) {
  // Display with grayscale: BW first, then LSB/MSB planes for 4-level gray.
#ifdef BOARD_HAS_PSRAM
  // The BW refresh leaves the framebuffer intact (the one-pass path relies on it too), so the
  // fallback may store it afterwards.
  ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
  if (showGrayFromCacheOnePass(image.cache, image.config.x, image.config.y, image.width, image.height)) return true;
  const bool stored = renderer.storeBwBuffer();
#else
  const bool stored = renderer.storeBwBuffer();
  ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
#endif
  image.drawGrayPlanes(renderer);
  return stored;
}

void MangaReaderActivity::renderFullPage() {
  const GfxRenderer::PhysicalScope physical(renderer);  // page pictures are fitted in panel pixels
  renderer.clearScreen();
  // Cleared up front, not just assigned once the geometry works out: the paths below display a
  // placeholder and return early (no image, no decoder, an unreadable header), and a stale true
  // from the last rotated page would have touch resolving rotated over an unrotated screen. The
  // geometry sets the real value further down.
  displayedRotated_ = false;
  displayedMap_.valid = false;

  std::string imgPath = book->getPageImagePath(currentPage);
  if (imgPath.empty()) {
    showPageLoadError(renderer);
    return;
  }

  // Use the image decoder (supports JPG/PNG/BMP) for proper grayscale rendering.
  ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(imgPath);
  if (!decoder) {
    showPageLoadError(renderer);
    return;
  }

  // Only JPEG/PNG pages stream a .2bp pixel cache; the BMP converter renders straight to the
  // framebuffer and never writes one, so for a BMP page the cache would be a guaranteed miss on
  // every plane -- an SD open attempt for nothing. Skip it entirely for BMP (mirrors the
  // panelCropIsBmp guard in renderPanelZoom). Note the 1-bit BMP fast path below returns before
  // any cache use anyway; this covers the >=8-bit BMP page case.
  const bool useCache = !FsHelpers::hasBmpExtension(imgPath);
  const std::string cachePath =
      useCache ? book->getCachePath() + "/page_" + std::to_string(currentPage) + ".2bp" : std::string();

  // One open serves this whole page turn: the header below, then all three render passes. On
  // device an open costs ~85ms (SdFat walks a FAT directory holding a chapter's worth of cache
  // entries), so the open-per-pass this replaces was the single largest cost of a page turn --
  // larger than any pass's own read. Kept alive until the last pass has run.
  PixelCacheIO::Reader cache;
  if (useCache) cache.open(cachePath);

  FullPageGeom g;
  if (!resolveFullPageGeom(imgPath, *decoder, cache, g)) {
    showPageLoadError(renderer);
    return;
  }

  displayedRotated_ = g.rotated;
  displayedMap_ = HoldMap{true,
                          g.x,
                          g.y,
                          g.destWidth,
                          g.destHeight,
                          0,
                          0,
                          book ? book->getPageImgWidth(currentPage) : 0,
                          book ? book->getPageImgHeight(currentPage) : 0};
  displayedMap_.valid = displayedMap_.sw > 0 && displayedMap_.sh > 0;

  RenderConfig config;
  config.x = g.x;
  config.y = g.y;
  config.maxWidth = g.screenW;
  config.maxHeight = g.screenH;
  config.useGrayscale = true;
  config.useDithering = true;
  config.whitenPaper = true;
  config.cachePath = cachePath;

  const CachedImage image{imgPath, *decoder, config, cache, g.destWidth, g.destHeight};

  // 1-bit BMP fast path: pure black/white content needs no 4-level gray refresh, so render a
  // single BW pass and one FAST wave -- no grayscale planes, no displayGrayBuffer, no pixel
  // cache. Roughly halves the page render for line-art manga (the whole point of BMP support).
  const bool bwOnly = currentPageBwOnly;
  char pageNumber[32];
  snprintf(pageNumber, sizeof(pageNumber), "%u/%u", currentPage + 1, book->getPageCount());
  const auto drawPage = [&] {
    if (bwOnly) {
      renderer.setRenderMode(GfxRenderer::BW);
      decoder->decodeToFramebuffer(imgPath, renderer, config);
    } else {
      image.drawBase(renderer);
    }
    drawWordOutline();
    drawCornerLabel(renderer, pageNumber, g.screenW, g.screenH, /*rightCorner=*/true);
  };
  drawPage();

  if (bwOnly) {
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  } else if (!showFullPageInGray(image)) {
    // No memory for a copy of the page: draw it again. Popups are drawn over it, and the panel
    // compares the next page with it.
    LOG_DBG("MRA", "Page copy did not fit; drawing the page again");
    renderer.clearScreen();
    drawPage();
    renderer.cleanupGrayscaleWithFrameBuffer();
  }

  if (g.rotated) {
    renderer.setOrientation(static_cast<GfxRenderer::Orientation>(g.savedOrientation));
  }

  // Arm the idle prefetch of the next page's pixel cache (see warmNextCache()).
  nextPagePrefetched = false;
  fullPageRenderedMs = millis();
}

void MangaReaderActivity::prefetchNextPageCache() {
  // Don't even build a job while a render is active/queued: the worker would only defer via its
  // cancel probe, so posting now is pure churn -- a task wake-up plus fresh path strings every
  // idle tick for the render's whole duration (heap-fragmentation smell). Retry next tick.
  if (RenderLock::peek()) return;
  if (!book) {
    nextPagePrefetched = true;
    return;
  }
  const uint32_t upcomingPage = currentPage + 1;
  if (upcomingPage >= book->getPageCount()) {
    nextPagePrefetched = true;
    return;
  }
  // BMP pages don't stream a .2bp cache (the BMP converter renders straight to the framebuffer),
  // so there's nothing to warm. BMP is uncompressed, so the page-turn decode is cheap anyway.
  const std::string imgPath = book->getPageImagePath(upcomingPage);
  if (imgPath.empty() || FsHelpers::hasBmpExtension(imgPath)) {
    nextPagePrefetched = true;
    return;
  }
  // Everything that touches the SD or decodes runs on the prefetch worker: a ~1s decode on this
  // input-polling task would drop button presses (see MangaPrefetchWorker.h).
  MangaPrefetchWorker::Job job;
  job.isPanel = false;
  job.gen = pageGeneration;
  job.imgPath = imgPath;
  job.cachePath = book->getCachePath() + "/page_" + std::to_string(upcomingPage) + ".2bp";
  postPrefetchJob(std::move(job));  // screen dims for the geometry math are captured in the post
}

ImageToFramebufferDecoder* MangaReaderActivity::openCurrentPanelCrop(std::string& cropPath) {
  if (currentPanel < 0 || currentPanel >= static_cast<int>(panels.size())) return nullptr;

  // Crop known missing/invalid from an earlier probe: fall back without touching the SD.
  if (panelDims[currentPanel].w < 0) return nullptr;

  cropPath = panelCropPath(currentPanel);
  ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(cropPath);
  // Defensive: getDecoder returns null only for an unsupported extension, and crop paths are
  // always .jpg/.bmp -- shouldn't happen. Fall back without poisoning the dims slot.
  if (!decoder) return nullptr;

  // Crop dimensions are static per file: probe the JPEG header only the first time; a failure
  // is cached as -1 so a missing/corrupt crop doesn't re-probe on every entry. Prefetch fills
  // this slot too, so a prefetched panel enters without any header parse.
  if (panelDims[currentPanel].w == 0) {
    ImageDimensions dims = {0, 0};
    if (!decoder->getDimensions(cropPath, dims) || dims.width <= 0 || dims.height <= 0) {
      panelDims[currentPanel] = {-1, -1};
      return nullptr;
    }
    panelDims[currentPanel] = {dims.width, dims.height};
  }
  return decoder;
}

void MangaReaderActivity::showPanelGrayUpgrade(const CachedImage& image) {
  // Deferred upgrade: the BW image is already on screen (initial entry showed it), so skip the BW
  // wave entirely. Store the BW framebuffer, rebuild the LSB/MSB planes from the now-warm pixel
  // cache, and show the combined 4-level gray in one wave.
#ifdef BOARD_HAS_PSRAM
  const bool grayDone =
      showGrayFromCacheOnePass(image.cache, image.config.x, image.config.y, image.width, image.height);
#else
  constexpr bool grayDone = false;
#endif
  if (grayDone) {
    // Planes were built from the pixel cache in one read.
  } else if (!renderer.storeBwBuffer()) {
    // The fast BW panel is already on screen, so just skip the gray upgrade (no clearScreen, no
    // plane build, no restoreBwBuffer of chunks that were never stored) and leave the BW image up.
    LOG_ERR("MRA", "storeBwBuffer OOM; keeping on-screen BW panel, skipping gray upgrade");
  } else {
    image.drawGrayPlanes(renderer);
  }
}

void MangaReaderActivity::renderPanelZoom() {
  const GfxRenderer::PhysicalScope physical(renderer);  // panel crops are fitted in panel pixels
  displayedRotated_ = false;  // see renderFullPage(): every early return below falls back to it
  displayedMap_.valid = false;
  // Deferred-grayscale phase (see the panelGray* flags in the header). true means the BW image is
  // already displayed on the e-ink from the initial entry, so this pass skips the BW refresh wave
  // and only adds the 4-level gray wave; false is a fresh entry that shows BW and re-defers the gray
  // wave. Both phases still repopulate the BW *framebuffer* below (a cheap warm-cache read, not an
  // e-ink wave): the upgrade needs it as the base for displayGrayBuffer, and rebuilding it keeps the
  // stored snapshot correct independent of any transient overlay (e.g. a bookmark popup) drawn into
  // the framebuffer after the fresh entry. Consume the request up front. Clear panelGrayPending on
  // every entry: the fresh-entry branch below re-arms it only on success, so any fallback path
  // leaves nothing pending for loop() to upgrade.
  const bool grayUpgrade = panelGrayUpgrade.exchange(false);
  panelGrayPending = false;

  renderer.clearScreen();

  std::string panelImgPath;
  ImageToFramebufferDecoder* decoder = openCurrentPanelCrop(panelImgPath);
  if (!decoder) {
    renderFullPage();
    return;
  }

  // Panel-zoom is genuinely in use (a crop resolved and will render): arm the idle prefetches
  // (see warmNextCache()). Armed only here so books whose crops never render don't trigger speculative
  // prefetch work.
  panelPrefetchArmed = true;

  const PanelGeom g = applyPanelGeometry(panelDims[currentPanel].w, panelDims[currentPanel].h);
  displayedRotated_ = g.rotated;
  {
    const auto& p = panels[currentPanel];
    displayedMap_ = HoldMap{p.cropW > 0 && p.cropH > 0, g.x, g.y, g.fitW, g.fitH, p.cropX, p.cropY, p.cropW, p.cropH};
  }
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();

  // 1-bit BMP panels render BW-only (single fast wave, no gray planes, no .2bp cache) -- the same
  // fast path a mono full page uses. Grayscale (JPEG or >=8-bit BMP) panels take the cached
  // BW+LSB+MSB path below.
  const bool bwOnly = panelsBwOnly;
  // Only JPEG panels stream a .2bp pixel cache; the BMP converter renders straight to the
  // framebuffer and never writes one, so for any BMP crop the cache would be a guaranteed miss --
  // an SD open attempt per plane for nothing. Skip the cache entirely for BMP.
  const bool useCache = !panelCropIsBmp;
  const std::string cachePath =
      useCache ? book->getCachePath() + "/p" + std::to_string(currentPage) + "_" + std::to_string(currentPanel) + ".2bp"
               : std::string();
  RenderConfig config;
  config.x = g.x;
  config.y = g.y;
  config.maxWidth = g.fitW;
  config.maxHeight = g.fitH;
  config.useExactDimensions = true;
  config.allowUpscale = true;  // panel zoom: a small mono crop should fill the screen
  config.useGrayscale = !bwOnly;
  config.useDithering = !bwOnly;
  config.whitenPaper = true;
  config.cachePath = cachePath;

  // One open for every pass this render performs -- the BW rebuild here plus, on a deferred gray
  // upgrade, both plane passes below. See the Reader comment in renderFullPage(): an open is
  // ~85ms, so an upgrade under the old open-per-pass API spent ~255ms of its ~400ms budget just
  // reopening the same crop. Not opened for a BW-only panel, which never touches the cache.
  PixelCacheIO::Reader cache;
  if (useCache && !bwOnly) cache.open(cachePath);

  const CachedImage image{panelImgPath, *decoder, config, cache, g.fitW, g.fitH};

  // Populate the BW framebuffer. BW-only decodes the 1-bit BMP straight to BW; the grayscale path
  // renders from the .2bp pixel cache when warm (revisited/prefetched JPEG panel) and only decodes
  // on a cold pass (or always, for a cacheless BMP crop), same as renderFullPage().
  if (bwOnly) {
    renderer.setRenderMode(GfxRenderer::BW);
    decoder->decodeToFramebuffer(panelImgPath, renderer, config);
  } else {
    image.drawBase(renderer);
  }

  drawWordOutline();

  // Panel indicator and status
  char statusBuf[48];
  snprintf(statusBuf, sizeof(statusBuf), "%d/%d  %u/%u", currentPanel + 1, (int)panels.size(), currentPage + 1,
           book->getPageCount());
  drawCornerLabel(renderer, statusBuf, screenW, screenH, /*rightCorner=*/true);

  // "Panels" hint: always shown in panel-zoom, indicates this mode and
  // that Confirm opens the full reader menu (with Word Lookup, Translate, etc.)
  drawCornerLabel(renderer, tr(STR_PANELS_MODE_HINT), screenW, screenH, /*rightCorner=*/false);

  if (bwOnly) {
    // Single black-and-white wave; no grayscale planes, nothing to defer. A panel step counts as a
    // page for the refresh cadence: ghosts of the previous panel are what the cleanup is for.
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  } else if (!grayUpgrade) {
    // Fresh entry: show the BW image with one FAST wave and defer the slower 4-level gray wave to a
    // dwell (loop() requests it once the reader stops stepping). Rapid panel-to-panel navigation
    // thus pays a single wave per panel instead of two. The BW pass above also streamed the .2bp
    // cache (for JPEG crops), so the deferred upgrade reads those pixels back instead of re-decoding.
    // A cleanup preconditions now, ahead of the planes the upgrade writes.
    if (!ReaderUtils::cleanGrayBaseIfDue(renderer, pagesUntilFullRefresh, /*planesFollowNow=*/false)) {
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      pagesUntilFullRefresh--;
    }
    panelGrayPending = true;
  } else {
    showPanelGrayUpgrade(image);
  }

  if (g.rotated) {
    renderer.setOrientation(static_cast<GfxRenderer::Orientation>(g.savedOrientation));
  }

  // Arm the idle prefetch/upgrade dwell for the panel the user steps to next (see warmNextCache()) -- but
  // only from a fresh render. Re-arming on the deferred gray upgrade would restart the 400ms window
  // and needlessly delay the next-panel prefetch, which is gated on the same panelRenderedMs;
  // leaving it lets prefetch start as soon as the upgrade finishes.
  if (!grayUpgrade) {
    panelRenderedMs = millis();
    nextPanelPrefetched = (currentPanel + 1 >= static_cast<int>(panels.size()));
  }
}

PanelGeom MangaReaderActivity::applyPanelGeometry(const int imgWidth, const int imgHeight) {
  const int savedOrientation = renderer.getOrientation();
  PanelGeom g = computePanelGeom(imgWidth, imgHeight, renderer.getScreenWidth(), renderer.getScreenHeight(),
                                 SETTINGS.rotateMangaPanels != 0);
  g.savedOrientation = savedOrientation;
  if (g.rotated) {
    renderer.setOrientation(static_cast<GfxRenderer::Orientation>((savedOrientation + 3) % 4));
  }
  return g;
}

// Idle-time twin of renderPanelZoom's decode: warms the panel's .2bp pixel cache (and its
// dimension slot) so entering the panel costs a cache read instead of a JPEG decode. This is
// only the loop-side gate; the SD probes and the decode itself run on the prefetch worker.
void MangaReaderActivity::prefetchPanelCache(const int panelIdx) {
  // See prefetchNextPageCache: no job building while a render is active/queued.
  if (RenderLock::peek()) return;
  std::atomic<bool>& doneFlag = (viewMode == ViewMode::FullPage) ? firstPanelPrefetched : nextPanelPrefetched;
  if (!book || panelIdx < 0 || panelIdx >= static_cast<int>(panels.size())) {
    doneFlag = true;
    return;
  }
  // BMP panels don't stream a .2bp cache (the BMP converter renders straight to the framebuffer),
  // and mono panels render BW-only on entry anyway -- nothing to warm, and probing the (never
  // written) .2bp would re-run this every idle tick. BMP decode is cheap, so skip the prefetch.
  if (panelCropIsBmp) {
    doneFlag = true;
    return;
  }
  MangaPrefetchWorker::Job job;
  job.isPanel = true;
  job.isFirstPanel = (viewMode == ViewMode::FullPage);
  job.panelIdx = panelIdx;
  job.gen = pageGeneration;
  // Paths are built HERE, on the loop task that owns currentPage/panelCropIsBmp -- the worker
  // must never call panelCropPath() itself, since a page turn mid-job would make it read
  // half-updated state. A stale captured path at worst writes a correct cache for the old page.
  job.imgPath = panelCropPath(panelIdx);
  job.cachePath = book->getCachePath() + "/p" + std::to_string(currentPage) + "_" + std::to_string(panelIdx) + ".2bp";
  postPrefetchJob(std::move(job));
}

void MangaReaderActivity::postPrefetchJob(MangaPrefetchWorker::Job&& job) {
  // Base dims captured at onEnter -- no renderer read here, so posting can never race a render
  // task's transient orientation change (see the header note on baseScreenW/baseScreenH).
  job.screenW = baseScreenW;
  job.screenH = baseScreenH;
  job.rotatePanels = SETTINGS.rotateMangaPanels != 0;
  prefetchWorker.post(std::move(job));
}

void MangaReaderActivity::applyPrefetchResult() {
  // Loop task only. Worker results are applied here -- never by the worker itself -- so every
  // panelDims write keeps the established "loop task writes under RenderLock" discipline, and
  // the worker can stay lock-free (see MangaPrefetchWorker.h).
  if (!prefetchWorker.hasResult()) return;
  const auto& job = prefetchWorker.job();
  const auto& result = prefetchWorker.result();
  const bool genOk = (job.gen == pageGeneration);
  if (result.dimsValid && genOk) {
    // NEVER block the input task on the rendering mutex: a blocking acquire here stalls loop()
    // -- and button polling with it -- for a render's whole duration (observed on-device: a
    // 2.7s loop stall when a cancelled warm's dims were applied during a 3.3s panel decode).
    // A peek()-then-lock guard still had a TOCTOU window (the render task can take the mutex
    // between the check and the constructor), so use the non-blocking acquire: either we hold
    // the lock right now, or the whole application defers to a later tick -- the result stays
    // pending, and the worker refuses new jobs while it is, so nothing is lost.
    RenderLock lock{RenderLock::Try{}};
    if (!lock.held()) return;
    if (job.panelIdx >= 0 && job.panelIdx < static_cast<int>(panelDims.size())) {
      panelDims[job.panelIdx] = result.dims;
    }
  }
  if (result.completed && genOk) {
    std::atomic<bool>& doneFlag =
        job.isPanel ? (job.isFirstPanel ? firstPanelPrefetched : nextPanelPrefetched) : nextPagePrefetched;
    doneFlag = true;
  }
  // A stale-generation or deferred (cancelled) job marks nothing: the flags for the current page
  // are still false, so the dwell logic naturally re-posts a fresh job.
  prefetchWorker.releaseResult();
}

void MangaReaderActivity::openPanelAfterRender(const MenuPanel panel) {
  panelPageReady.store(false, std::memory_order_relaxed);
  panelAfterRender.store(panel, std::memory_order_relaxed);
  requestUpdate();
}

void MangaReaderActivity::launchWordLookupCurrentView() {
  // In panel zoom, look up just that panel's text. In full-page view,
  // combine every panel's text on the page so lookup still works
  // without having to zoom into each panel individually.
  if (!book) return;
  if (!DictIndex::isAvailable()) {
    LOG_ERR("MANGA", "Word lookup: no dictionary (%s / %s)", DictIndex::vocabIdxPath(), DictIndex::vocabDatPath());
    return;
  }
  LOG_DBG("MANGA", "Word lookup: page %u panel %d", static_cast<unsigned>(currentPage), currentPanel);
  // With line geometry the page itself becomes the selector; the text-only panel remains for
  // volumes converted before line boxes existed.
  if (enterWordSelect()) return;
  launchWordLookupAt(viewText(), -1);
}

std::string MangaReaderActivity::viewText() const {
  std::string text;
  for (const auto* tb : viewTextBlocks()) {
    if (!text.empty()) text += WordSelectionScan::kBlockSeparator;
    text += tb->text;
  }
  return text;
}

void MangaReaderActivity::dropLookupPrescan() {
  if (!prescan_) return;
  prescan_.reset();
  DictIndex::releaseCaches();
}

void MangaReaderActivity::stepLookupPrescan() {
  const ResidentFiles::LoadLimit oneLoad(1);  // one index load per slice, not a long stall
  // Same pacing as ReaderIdleWork::stepLookupScan().
  constexpr unsigned long PRESCAN_REST_MS = 1500;
  constexpr uint32_t PRESCAN_SLICE_MS = 25;
  constexpr uint32_t PRESCAN_MIN_ALLOC = 40 * 1024;
  const int panel = currentPanel + 1;
  if (prescan_ && (prescanPage_ != currentPage || prescanPanel_ != panel)) dropLookupPrescan();  // moved on
  const unsigned long shownMs = viewMode == ViewMode::PanelZoom ? panelRenderedMs.load() : fullPageRenderedMs.load();
  if (!book || HalMemory::getPsramHeap().totalBytes == 0 || !DictIndex::isAvailable() || shownMs == 0 ||
      millis() - shownMs < PRESCAN_REST_MS || mappedInput.anyButtonDownRaw()) {
    return;
  }
  const std::string cachePath = book->getCachePath() + "/wlscan.bin";
  if (!prescan_) {
    if (prescanPage_ == currentPage && prescanPanel_ == panel) return;  // done (or tried) here
    if (ESP.getMaxAllocHeap() < PRESCAN_MIN_ALLOC) return;
    prescanPage_ = currentPage;
    prescanPanel_ = panel;
    const std::string text = viewText();
    if (text.empty()) return;
    auto scan = makeUniqueNoThrow<WordSelectionScan>();
    if (!scan) return;
    scan->initFromUtf8Text(text);  // as the lookup's text constructor builds it, or the cache would not match
    if (scan->tryLoadCache(cachePath, static_cast<uint16_t>(currentPage), static_cast<uint16_t>(panel))) return;
    prescan_ = std::move(scan);
    return;
  }
  if (!prescan_->step(PRESCAN_SLICE_MS)) return;
  // A truncated scan is refused by saveCache() itself; the lookup then scans on open as before.
  prescan_->saveCache(cachePath, static_cast<uint16_t>(currentPage), static_cast<uint16_t>(panel),
                      WordSelectionScan::kNoRestoredCursor);
  LOG_DBG("MRA", "Lookup prescan of page=%u panel=%d done", static_cast<unsigned>(currentPage), panel);
  dropLookupPrescan();
}

std::vector<const manga::TextBlock*> MangaReaderActivity::viewTextBlocks() const {
  // The text a lookup from this view covers, in reading order: the zoomed panel's, or every
  // panel's on a full page. launchWordLookupCurrentView() and the hold's hit test both go through
  // here, so the character a hold resolves to indexes the same text the lookup scans.
  std::vector<const manga::TextBlock*> blocks;
  const auto addBlocks = [&blocks](const manga::Panel& panel) {
    std::transform(panel.textBlocks.begin(), panel.textBlocks.end(), std::back_inserter(blocks),
                   [](const manga::TextBlock& tb) { return &tb; });
  };
  if (currentPanel >= 0 && currentPanel < static_cast<int>(panels.size())) {
    addBlocks(panels[currentPanel]);
  } else {
    std::for_each(panels.begin(), panels.end(), addBlocks);
  }
  return blocks;
}

namespace {
// Codepoints of a UTF-8 string, line breaks included.
std::vector<uint32_t> decodeUtf8(const std::string& s) {
  std::vector<uint32_t> out;
  out.reserve(s.size() / 2);
  for (size_t b = 0; b < s.size();) {
    const uint32_t cp = utf8DecodeAt(s, b);
    if (cp == 0) break;  // cut-off trailing sequence (or NUL)
    out.push_back(cp);
  }
  return out;
}

bool isUprightAlnum(const uint32_t cp) {
  return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
}
bool isBang(const uint32_t cp) { return cp == '!' || cp == '?' || cp == 0xFF01 || cp == 0xFF1F; }

// Start offsets (within `line`) of the cells manga lettering puts the line in: one per character,
// except that a short run of Latin letters/digits ("360") or a doubled !/? ("!!", "!?") is set
// upright in a single cell. Counting those as several cells would push every later character of
// the line one or more cells off.
std::vector<size_t> lineCells(const std::vector<uint32_t>& line) {
  std::vector<size_t> cells;
  for (size_t i = 0; i < line.size();) {
    cells.push_back(i);
    if (isUprightAlnum(line[i])) {
      size_t j = i;
      while (j < line.size() && j - i < 4 && isUprightAlnum(line[j])) j++;
      i = j;
    } else if (isBang(line[i]) && i + 1 < line.size() && isBang(line[i + 1])) {
      i += 2;
    } else {
      i++;
    }
  }
  return cells;
}
}  // namespace

void MangaReaderActivity::captureBaseScreen() {
  const GfxRenderer::PhysicalScope physical(renderer);
  baseScreenW = renderer.getScreenWidth();
  baseScreenH = renderer.getScreenHeight();
}

bool MangaReaderActivity::holdTarget(const int touchX, const int touchY, std::string& text, int& glyph) const {
  // Touches come in logical units, the drawn rect is in panel pixels.
  int x = touchX, y = touchY, unusedW = 0, unusedH = 0;
  renderer.physicalRect(x, y, unusedW, unusedH);
  const HoldMap& m = displayedMap_;
  if (!m.valid || m.dw <= 0 || m.dh <= 0) return false;
  if (x < m.dx || y < m.dy || x >= m.dx + m.dw || y >= m.dy + m.dh) return false;
  // Onto the page image the text boxes are measured in.
  const int px = m.sx + static_cast<int>(static_cast<int64_t>(x - m.dx) * m.sw / m.dw);
  const int py = m.sy + static_cast<int>(static_cast<int64_t>(y - m.dy) * m.sh / m.dh);

  const auto blocks = viewTextBlocks();
  int bestBlock = -1;
  int bestLine = -1;
  int bestDistance = INT_MAX;
  for (size_t b = 0; b < blocks.size(); b++) {
    const auto& lines = blocks[b]->lines;
    for (size_t l = 0; l < lines.size(); l++) {
      const auto& lb = lines[l];
      const int dx = px < lb.x ? lb.x - px : (px >= lb.x + lb.w ? px - (lb.x + lb.w - 1) : 0);
      const int dy = py < lb.y ? lb.y - py : (py >= lb.y + lb.h ? py - (lb.y + lb.h - 1) : 0);
      const int distance = std::max(dx, dy);
      if (distance < bestDistance) {
        bestDistance = distance;
        bestBlock = static_cast<int>(b);
        bestLine = static_cast<int>(l);
      }
    }
  }
  if (bestBlock < 0) return false;
  const auto& block = *blocks[bestBlock];
  const auto& lb = block.lines[bestLine];
  // Within about a character of a line the intent is unambiguous; further out (the artwork, an
  // empty corner of the bubble) is not a word at all.
  const int cellSize = block.vertical ? lb.w : lb.h;
  if (bestDistance > std::max(8, cellSize)) return false;

  // Text of the whole view, and where this line starts in it. Line breaks are not glyphs to the
  // lookup's scan, so they are not counted.
  int base = 0;
  for (int b = 0; b < bestBlock; b++) {
    const auto cps = decodeUtf8(blocks[b]->text);
    base += static_cast<int>(std::count_if(cps.begin(), cps.end(), [](const uint32_t cp) { return cp != '\n'; }));
  }
  const auto cps = decodeUtf8(block.text);
  std::vector<uint32_t> line;
  int lineIndex = 0;
  for (const uint32_t cp : cps) {
    if (cp == '\n') {
      if (lineIndex == bestLine) break;
      lineIndex++;
      continue;
    }
    if (lineIndex == bestLine) {
      line.push_back(cp);
    } else {
      base++;
    }
  }
  if (line.empty()) return false;

  // The cell under the point: the line's length split evenly into its cells. Clamped, so a hold
  // just past either end lands on the first or last character.
  const auto cells = lineCells(line);
  const int along = block.vertical ? py - lb.y : px - lb.x;
  const int length = std::max(1, block.vertical ? static_cast<int>(lb.h) : static_cast<int>(lb.w));
  const int cell =
      std::clamp(static_cast<int>(static_cast<int64_t>(along) * static_cast<int64_t>(cells.size()) / length), 0,
                 static_cast<int>(cells.size()) - 1);

  text = viewText();
  glyph = base + static_cast<int>(cells[cell]);
  return true;
}

void MangaReaderActivity::launchWordLookupAt(std::string combined, const int glyph) {
  if (!book || !DictIndex::isAvailable()) return;
  dropLookupPrescan();  // the lookup scans (or loads the cache) itself
  const ViewMode returnMode = viewMode;
  if (combined.empty()) return;
  // Dictionary text needs the comic's CJK SD fallback. Restore it only for the child activity,
  // then return its memory to the page decoder before the manga redraws.
  {
    RenderLock lock;
    sdFontSystem.ensureLoaded(renderer);
    sdFontSystem.setCjkFallbackNeeded(renderer, mangaScript(book.get()));
  }
  auto lookup = makeUniqueNoThrow<EpubReaderWordLookupActivity>(
      renderer, mappedInput, combined, book->getCachePath() + "/wlscan.bin", static_cast<uint16_t>(currentPage),
      static_cast<uint16_t>(currentPanel + 1), glyph);
  if (!lookup) {
    LOG_ERR("MRA", "OOM: word lookup");
    RenderLock lock;
    sdFontSystem.releaseAllResidentFonts(renderer);
    sdFontSystem.setCjkFallbackNeeded(renderer, CjkScript::None);
    return;
  }
  lookup->setMiningContext({book->getTitle(), book->getAuthor(), {}, book->getLanguage(), book->getFolder()});
  lookup->setPageTurnReversed(SETTINGS.reversePageTurn != 0);
  startActivityForResult(std::move(lookup), [this, returnMode](const ActivityResult&) {
    {
      RenderLock lock;
      sdFontSystem.releaseAllResidentFonts(renderer);
      sdFontSystem.setCjkFallbackNeeded(renderer, CjkScript::None);
      viewMode = returnMode;
    }
    requestUpdate();
  });
}

void MangaReaderActivity::saveProgress() {
  if (!book) return;
  std::string cachePath = book->getCachePath();
  // A step to another panel of the first page is a move too. Panels Only is saved with the next move.
  if (currentPanel == openedPanel && mustKeepSavedPage(cachePath)) return;

  if (!Storage.exists(cachePath.c_str())) {
    Storage.mkdir(cachePath.c_str());
  }

  // The end-of-book screen saves one past the last page, which every progress reader shows as 100%.
  const uint32_t count = book->getPageCount();
  const bool finished = currentPage >= count || (openedFinished && count > 0 && currentPage == count - 1);
  const uint32_t savedPage = finished ? count : currentPage;
  uint8_t data[8];
  data[0] = savedPage & 0xFF;
  data[1] = (savedPage >> 8) & 0xFF;
  data[2] = (savedPage >> 16) & 0xFF;
  data[3] = (savedPage >> 24) & 0xFF;
  int16_t panelVal = static_cast<int16_t>(currentPanel);
  memcpy(data + 4, &panelVal, 2);
  data[6] = panelsOnlyMode ? 1 : 0;
  data[7] = panelPrefetchArmed ? 1 : 0;

  if (ProgressFile::writeAtomic(cachePath, data, sizeof(data))) progressKnown = true;
}

void MangaReaderActivity::loadProgress() {
  if (!book) return;
  std::string cachePath = book->getCachePath();

  HalFile f;
  if (ProgressFile::openForRead("MNG", cachePath, f)) {
    uint8_t data[8] = {};
    const int bytesRead = f.read(data, sizeof(data));
    if (bytesRead >= 6) {
      progressKnown = true;
      currentPage = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
      int16_t panelVal;
      memcpy(&panelVal, data + 4, 2);
      currentPanel = panelVal;
      // Six-byte progress files predate this setting and default to normal full-page mode.
      panelsOnlyMode = bytesRead >= 7 && data[6] != 0;
      // Panel zoom was used in this book before: warm first panels from the first page shown.
      panelPrefetchArmed = (bytesRead >= 8 && data[7] != 0) || panelsOnlyMode || currentPanel >= 0;

      // A page past the end is a finished book: open on its last page.
      openedFinished = currentPage >= book->getPageCount();
      if (openedFinished) {
        currentPage = book->getPageCount() > 0 ? book->getPageCount() - 1 : 0;
        currentPanel = -1;
      }

      viewMode = (currentPanel >= 0) ? ViewMode::PanelZoom : ViewMode::FullPage;
    }
  }
}

// The page's OCR text, or "Page N" when it has none.
std::string MangaReaderActivity::bookmarkSummary() const {
  std::string pageText;
  for (const auto& panel : panels) {
    for (const auto& tb : panel.textBlocks) {
      if (!pageText.empty()) pageText += '\n';
      pageText += tb.text;
    }
  }
  return pageText.empty() ? PagedReaderActivity::bookmarkSummary() : BookmarkUtil::sanitizeBookmarkSummary(pageText);
}

void MangaReaderActivity::launchMenu() {
  if (!book) return;

  const int totalPages = static_cast<int>(book->getPageCount());
  const int curPage = static_cast<int>(currentPage) + 1;
  const int bookProgressPercent = totalPages > 0 ? static_cast<int>((currentPage + 1) * 100 / totalPages) : 0;

  // hasWordLookup gates whether the item appears at all -- stable for the
  // whole book (dictionary installed), so it never shifts other items.
  // hasPageText reflects THIS page/panel specifically and only dims
  // Word Lookup/Translate/QR rather than hiding them, since OCR'd text
  // availability varies panel-to-panel.
  const bool hasWordLookup = DictIndex::isAvailable();
  bool hasPageText = false;
  if (panelsLoaded) {
    if (currentPanel >= 0 && currentPanel < static_cast<int>(panels.size())) {
      hasPageText = !panels[currentPanel].textBlocks.empty();
    } else {
      hasPageText = std::any_of(panels.begin(), panels.end(), [](const auto& p) { return !p.textBlocks.empty(); });
    }
  }

  // hasFootnotes=false (no footnotes in manga); mangaMode=true hides Look Up (Word Lookup
  // covers OCR'd text) and routes READER_SETTINGS below to a filtered Settings screen -- see
  // its case and SettingsActivity's mangaMode.
  startActivityForResult(
      makeUniqueNoThrow<EpubReaderMenuActivity>(renderer, mappedInput, book->getTitle(), curPage, totalPages,
                                                bookProgressPercent, SETTINGS.orientation,
                                                /*hasFootnotes=*/false, /*hasBookmarks=*/!bookmarks.empty(),
                                                /*hasWordLookup=*/hasWordLookup, /*verticalEnabled=*/false,
                                                /*furiganaEnabled=*/true, /*hasPageText=*/hasPageText,
                                                /*imageReaderMinimal=*/false, /*mangaMode=*/true,
                                                /*hideGenericLookup=*/false,
                                                /*showPanelsOnlyToggle=*/bookHasPanelCropCapability,
                                                /*panelsOnlyEnabled=*/panelsOnlyMode,
                                                /*scrubOnEnter=*/true),
      [this](const ActivityResult& result) {
        const auto& menu = std::get<MenuResult>(result.data);
        // Apply orientation change
        if (SETTINGS.orientation != menu.orientation) {
          SETTINGS.orientation = menu.orientation;
          SETTINGS.saveToFile();
          ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
        }
        // The speed is picked inside the menu, which stays open: it counts however the menu closes.
        autoTurn.select(menu.pageTurnOption);
        if (!result.isCancelled) onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
        requestUpdate();
      });
}

void MangaReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  if (handlePagedMenuAction(action)) return;
  switch (action) {
    case EpubReaderMenuActivity::MenuAction::READER_SETTINGS: {
      // Manga keeps Rotate Panels and the other applicable Reader settings, while hiding
      // EPUB-only text and image-rendering settings through SettingsActivity's mangaMode.
      // Restore SD fonts while Settings is open, then release that memory before manga redraws.
      {
        RenderLock lock;
        sdFontSystem.ensureLoaded(renderer);
      }
      auto settings = makeUniqueNoThrow<ReaderSettingsActivity>(renderer, mappedInput, /*initialCategory=*/1,
                                                                /*finishOnBack=*/true, mangaScript(book.get()),
                                                                /*dictionaryLanguage=*/std::string{},
                                                                /*mangaMode=*/true, /*hideMangaOnlySettings=*/false);
      if (!settings) {
        {
          RenderLock lock;
          sdFontSystem.releaseAllResidentFonts(renderer);
        }
        showLowMemory();
        return;
      }
      startActivityForResult(std::move(settings), [this](const ActivityResult&) {
        ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
        captureBaseScreen();
        {
          RenderLock lock;
          sdFontSystem.releaseAllResidentFonts(renderer);
        }
        launchMenu();
      });
      return;
    }
    case EpubReaderMenuActivity::MenuAction::WORD_LOOKUP:
      openPanelAfterRender(MenuPanel::WordLookup);
      return;
    case EpubReaderMenuActivity::MenuAction::TRANSLATE_PAGE: {
      // Same full-page fallback as WORD_LOOKUP above. Prefer a translation
      // already extracted offline during manga conversion (instant, no
      // network) over a live Gemini call.
      std::string combined;
      std::string preTranslated;
      if (currentPanel >= 0 && currentPanel < static_cast<int>(panels.size())) {
        const auto& panel = panels[currentPanel];
        for (const auto& tb : panel.textBlocks) {
          if (!combined.empty()) combined += '\n';
          combined += tb.text;
        }
        preTranslated = panel.translation;
      } else {
        for (const auto& panel : panels) {
          for (const auto& tb : panel.textBlocks) {
            if (!combined.empty()) combined += '\n';
            combined += tb.text;
          }
          if (!panel.translation.empty()) {
            if (!preTranslated.empty()) preTranslated += '\n';
            preTranslated += panel.translation;
          }
        }
      }
      if (!combined.empty()) {
        // The panel floats over the page, and the menu is still in the framebuffer: render()
        // puts the page back first, then loop() opens the panel.
        pendingTranslationSource = std::move(combined);
        pendingTranslation = std::move(preTranslated);
        openPanelAfterRender(MenuPanel::Translation);
        return;
      }
      break;
    }
    case EpubReaderMenuActivity::MenuAction::ROTATE_SCREEN:
      // Orientation already applied in the callback above
      break;
    case EpubReaderMenuActivity::MenuAction::TOGGLE_PANELS_ONLY:
      panelsOnlyMode = !panelsOnlyMode;
      if (panelsOnlyMode && pageHasPanelCrops) {
        currentPanel = firstPanelWithCrop;
        viewMode = ViewMode::PanelZoom;
      } else if (!panelsOnlyMode && currentPageHasImage) {
        currentPanel = -1;
        viewMode = ViewMode::FullPage;
      }
      saveProgress();
      break;
    case EpubReaderMenuActivity::MenuAction::GO_HOME: {
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      if (book) {
        std::string cachePath = book->getCachePath();
        if (Storage.exists(cachePath.c_str())) {
          Storage.removeDir(cachePath.c_str());
        }
      }
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DISPLAY_QR: {
      // Show the panel's (or, in full-page view, the whole page's) text as
      // a QR code -- same full-page fallback as WORD_LOOKUP/TRANSLATE_PAGE.
      std::string combined;
      if (currentPanel >= 0 && currentPanel < static_cast<int>(panels.size())) {
        for (const auto& tb : panels[currentPanel].textBlocks) {
          if (!combined.empty()) combined += '\n';
          combined += tb.text;
        }
      } else {
        for (const auto& panel : panels) {
          for (const auto& tb : panel.textBlocks) {
            if (!combined.empty()) combined += '\n';
            combined += tb.text;
          }
        }
      }
      if (!combined.empty()) {
        startActivityForResult(makeUniqueNoThrow<QrDisplayActivity>(renderer, mappedInput, std::move(combined)),
                               [this](const ActivityResult&) { requestUpdate(); });
        return;
      }
      requestUpdate();
      break;
    }
    default:
      // FOOTNOTES, TOGGLE_VERTICAL, TOGGLE_FURIGANA are not applicable for manga.
      break;
  }
}

bool MangaReaderActivity::enterWordSelect() {
  if (!displayedMap_.valid) return false;
  const auto blocks = viewTextBlocks();

  // Every character of the view text gets the cell it is set in: a line's length split evenly into
  // its cells (see lineCells()), each cell covering one character or one upright run.
  std::string text;
  std::vector<GlyphCell> cells;
  bool anyGeometry = false;
  for (size_t b = 0; b < blocks.size(); b++) {
    const auto& block = *blocks[b];
    if (!text.empty()) text += WordSelectionScan::kBlockSeparator;
    text += block.text;
    std::vector<uint32_t> line;
    int lineIndex = 0;
    auto flushLine = [&] {
      if (line.empty()) return;
      const bool hasBox = lineIndex < static_cast<int>(block.lines.size());
      const auto lineCellStarts = lineCells(line);
      const int n = static_cast<int>(lineCellStarts.size());
      for (int k = 0; k < n; k++) {
        const size_t end = k + 1 < n ? lineCellStarts[k + 1] : line.size();
        GlyphCell cell;
        if (hasBox) {
          const auto& lb = block.lines[lineIndex];
          cell.block = static_cast<int16_t>(b);
          cell.line = static_cast<int16_t>(lineIndex);
          if (block.vertical) {
            cell.x = lb.x;
            cell.w = lb.w;
            cell.y = static_cast<uint16_t>(lb.y + k * lb.h / n);
            cell.h = static_cast<uint16_t>(std::max(1, (k + 1) * lb.h / n - k * lb.h / n));
          } else {
            cell.y = lb.y;
            cell.h = lb.h;
            cell.x = static_cast<uint16_t>(lb.x + k * lb.w / n);
            cell.w = static_cast<uint16_t>(std::max(1, (k + 1) * lb.w / n - k * lb.w / n));
          }
          anyGeometry = true;
        }
        for (size_t g = lineCellStarts[k]; g < end; g++) cells.push_back(cell);
      }
      line.clear();
    };
    for (const uint32_t cp : decodeUtf8(block.text)) {
      if (cp == '\n') {
        flushLine();
        lineIndex++;
      } else {
        line.push_back(cp);
      }
    }
    flushLine();
  }
  if (!anyGeometry) return false;

  // The words themselves come from the same segmentation the lookup uses, so what is outlined is
  // exactly what Confirm will look up. A view's text is a few bubbles: scanning it all is quick.
  WordSelectionScan scan;
  scan.initFromUtf8Text(text);
  while (!scan.isDone()) scan.step(50);
  std::vector<SelectWord> words;
  for (size_t i = 0; i < scan.selectToAllIdx.size(); i++) {
    const size_t start = scan.selectToAllIdx[i];
    const size_t len = std::max<size_t>(scan.selectableGlyphs[i].matchLen, 1);
    if (start >= cells.size() || cells[start].block < 0) continue;  // nothing to outline
    words.push_back(SelectWord{static_cast<uint16_t>(start), static_cast<uint8_t>(std::min<size_t>(len, 255))});
  }
  if (words.empty()) return false;

  {
    RenderLock lock(*this);
    selectText_ = std::move(text);
    selectCells_ = std::move(cells);
    selectWords_ = std::move(words);
    selectCursor_ = 0;
    selectPage_ = currentPage;
    selectPanel_ = currentPanel;
    wordSelect_ = true;
    outlineOnlyUpdate_ = true;
  }
  requestUpdate();
  return true;
}

void MangaReaderActivity::exitWordSelect(const bool inPlace) {
  {
    RenderLock lock(*this);
    wordSelect_ = false;
    outlineOnlyUpdate_ = inPlace;
    selectWords_.clear();
    selectCells_.clear();
    selectText_.clear();
  }
  requestUpdate();
}

bool MangaReaderActivity::handleWordSelectInput() {
  if (!selectionIsCurrent()) {
    // The page or panel changed under it (a gesture page turn, the menu): drop it quietly. That
    // change already asked for a full render, which an outline-only update must not replace.
    exitWordSelect(/*inPlace=*/false);
    return false;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    exitWordSelect(/*inPlace=*/true);
    return true;
  }
  // Confirm, or the same shortcut that opened the selection (power click, a Word Lookup side
  // button): look the outlined word up. Two presses in, as the book panel works.
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || ReaderUtils::wordLookupPowerClick(mappedInput) ||
      ReaderUtils::wordLookupSideToggle(mappedInput)) {
    lookUpSelectedWord();
    return true;
  }
  // The keys that would turn the page move the outline instead -- exactly those keys, on exactly
  // the same edge (press or release, per the long-press setting), and in the same direction the
  // reader gives them, Reversed Page Turn included. Asking the reader's own detector is what makes
  // that hold: a hand-picked button list reacted on release, while the page turn had already
  // fired on the press and moved on to the next panel.
  // A remote's Next is always forward, as on the page, so its click skips the detector.
  int step = 0;
  if (!mappedInput.hasRemoteClick()) {
    const auto turn =
        ReaderUtils::detectPageTurnForOrientation(mappedInput, SETTINGS.reversePageTurn != 0, SETTINGS.orientation);
    step = turn.next ? 1 : (turn.prev ? -1 : 0);
  }
  if (step == 0) {
    // The other axis steps too, so the pair that is not the page-turn pair is not a dead end.
    using B = MappedInputManager::Button;
    if (mappedInput.wasPressed(B::ScreenDown) || mappedInput.wasPressed(B::NavNext)) {
      step = 1;
    } else if (mappedInput.wasPressed(B::ScreenUp) || mappedInput.wasPressed(B::NavPrevious)) {
      step = -1;
    }
  }
  if (step != 0) {
    const int count = static_cast<int>(selectWords_.size());
    const int next = std::clamp(selectCursor_ + step, 0, count - 1);
    if (next != selectCursor_) {
      {
        RenderLock lock(*this);
        selectCursor_ = next;
        outlineOnlyUpdate_ = true;
      }
      requestUpdate();
    }
    return true;
  }
  // Every other input -- touch, the menu, page turns by gesture -- belongs to the reader as usual,
  // except that turning the page or panel ends the selection (its words are no longer on screen).
  return false;
}

void MangaReaderActivity::lookUpSelectedWord() {
  // The lookup opens on this word; closing it returns here, still selecting, so the next word is
  // one press away. launchWordLookupAt takes the text by value -- keep ours for the next pick.
  const auto& word = selectWords_[static_cast<size_t>(selectCursor_)];
  launchWordLookupAt(selectText_, word.glyph);
}

bool MangaReaderActivity::handleHomeGesture() {
  if (!selectionIsCurrent()) return false;
  lookUpSelectedWord();
  return true;
}

void MangaReaderActivity::drawWordOutline() {
  pageInFramebuffer_ = true;
  drawnOutline_.clear();
  if (!selectionIsCurrent() || selectWords_.empty()) return;
  outlineBoxes(std::clamp(selectCursor_, 0, static_cast<int>(selectWords_.size()) - 1), drawnOutline_);
  invertBoxes(drawnOutline_);
}

void MangaReaderActivity::outlineBoxes(const int cursor, std::vector<OutlineBox>& out) const {
  const HoldMap& m = displayedMap_;
  if (!m.valid || m.sw <= 0 || m.sh <= 0 || cursor < 0 || cursor >= static_cast<int>(selectWords_.size())) return;
  const auto& word = selectWords_[static_cast<size_t>(cursor)];

  // One box per line the word is set on (a word can wrap to the next column), each the union of
  // its characters' cells, mapped from the page image into the frame being drawn.
  auto toX = [&](int px) { return m.dx + static_cast<int>(static_cast<int64_t>(px - m.sx) * m.dw / m.sw); };
  auto toY = [&](int py) { return m.dy + static_cast<int>(static_cast<int64_t>(py - m.sy) * m.dh / m.sh); };
  constexpr int kPad = 3;
  size_t g = word.glyph;
  const size_t end = std::min(selectCells_.size(), static_cast<size_t>(word.glyph) + word.len);
  while (g < end) {
    const GlyphCell& first = selectCells_[g];
    if (first.block < 0) {
      g++;
      continue;
    }
    int x1 = first.x, y1 = first.y, x2 = first.x + first.w, y2 = first.y + first.h;
    size_t h = g + 1;
    while (h < end && selectCells_[h].block == first.block && selectCells_[h].line == first.line) {
      const GlyphCell& c = selectCells_[h];
      x1 = std::min<int>(x1, c.x);
      y1 = std::min<int>(y1, c.y);
      x2 = std::max<int>(x2, c.x + c.w);
      y2 = std::max<int>(y2, c.y + c.h);
      h++;
    }
    const int sx1 = toX(x1) - kPad, sy1 = toY(y1) - kPad;
    out.push_back({static_cast<int16_t>(sx1), static_cast<int16_t>(sy1), static_cast<int16_t>(toX(x2) + kPad - sx1),
                   static_cast<int16_t>(toY(y2) + kPad - sy1)});
    g = h;
  }
}

void MangaReaderActivity::invertBoxes(const std::vector<OutlineBox>& boxes) const {
  constexpr int kLine = 2;
  for (const auto& b : boxes) {
    // Four strips that never overlap: a corner inverted twice would cancel out.
    renderer.invertRect(b.x, b.y, b.w, kLine);
    renderer.invertRect(b.x, b.y + b.h - kLine, b.w, kLine);
    renderer.invertRect(b.x, b.y + kLine, kLine, b.h - 2 * kLine);
    renderer.invertRect(b.x + b.w - kLine, b.y + kLine, kLine, b.h - 2 * kLine);
  }
}

bool MangaReaderActivity::updateOutlineInPlace() {
  if (!pageInFramebuffer_) return false;
  std::vector<OutlineBox> next;
  if (selectionIsCurrent() && !selectWords_.empty()) {
    outlineBoxes(std::clamp(selectCursor_, 0, static_cast<int>(selectWords_.size()) - 1), next);
  }
  if (drawnOutline_.empty() && next.empty()) return true;
  const GfxRenderer::PhysicalScope physical(renderer);
  // The boxes are in the page's frame, which a rotated page sets up for its whole render.
  const auto saved = renderer.getOrientation();
  if (displayedRotated_) renderer.setOrientation(static_cast<GfxRenderer::Orientation>((saved + 3) % 4));
  invertBoxes(drawnOutline_);  // XOR: restores the page under the old outline exactly
  invertBoxes(next);
  drawnOutline_ = std::move(next);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  if (displayedRotated_) renderer.setOrientation(saved);
  return true;
}

void MangaReaderActivity::fillSyncBook(PagedSyncBook& paged) const {
  paged.language = book->getLanguage();
  paged.series = book->getSeries();
  paged.seriesIndex = book->getSeriesIndex();
}

#ifdef BOARD_HAS_PSRAM
bool MangaReaderActivity::showGrayFromCacheOnePass(PixelCacheIO::Reader& cache, const int x, const int y, const int w,
                                                   const int h) {
  if (!cache.isOpen() || !renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Overlay).stripUploads) {
    return false;
  }
  const auto draw = [&] { return cache.render(renderer, x, y, w, h); };
  return grayPass.showOnePass(CallRef<bool>(draw));
}
#endif
