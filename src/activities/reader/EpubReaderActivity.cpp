// Opening and closing a book in EpubReaderActivity, its settings, progress, bookmarks, jumps and sync.

#include "EpubReaderActivity.h"

#include <BitmapHelpers.h>
#include <BlePageTurner.h>
#include <DictIndex.h>
#include <Epub/Kinsoku.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/blocks/ImageBlock.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_system.h>

#include <algorithm>
#include <optional>

#include "../../BookFonts.h"
#include "BookmarkEntry.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "EpubReaderUtils.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "ProgressMapper.h"
#include "ReaderActivity.h"
#include "ReaderUtils.h"
#include "ReadingStatsStore.h"
#include "SdCardFontSystem.h"
#include "SyncedPlace.h"
#include "activities/settings/HyphenationPackDownloadActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/CoverCache.h"
#include "components/UITheme.h"
#include "sync/SyncEngine.h"
#include "util/BookDictionary.h"
#include "util/BookmarkUtil.h"
#include "util/CjkScript.h"
#include "util/FinishedBookFolder.h"
#include "util/HyphenationPacks.h"
#include "util/PluginEvents.h"

namespace {
constexpr float bookmarkProgressEpsilon = 0.0001f;

int clampPercent(int percent) {
  if (percent < 0) {
    return 0;
  }
  if (percent > 100) {
    return 100;
  }
  return percent;
}

struct ProgressRange {
  float start;
  float end;
};

ProgressRange getPageProgressRange(const std::shared_ptr<Epub>& epub, const int spineIndex, const int page,
                                   const int pageCount) {
  if (pageCount <= 1) {
    return {epub->calculateProgress(spineIndex, 0.0f), epub->calculateProgress(spineIndex, 1.0f)};
  }

  const float step = 1.0f / static_cast<float>(pageCount - 1);
  const float anchor = std::clamp(static_cast<float>(page) * step, 0.0f, 1.0f);
  const float start = std::max(0.0f, anchor - (step * 0.5f));
  const float end = std::min(1.0f, anchor + (step * 0.5f));
  return {epub->calculateProgress(spineIndex, start), epub->calculateProgress(spineIndex, end)};
}

// The shown page as bookmarks are matched against it.
struct BookmarkedPage {
  int spineIndex;
  int page;
  int pageCount;
  ProgressRange pageRange;
};

// BookmarkMatch rule; ctx is a BookmarkedPage.
bool bookmarkMatchesProgress(const void* ctx, const BookmarkEntry& bookmark) {
  const auto* at = static_cast<const BookmarkedPage*>(ctx);
  if (bookmark.computedSpineIndex == at->spineIndex && bookmark.computedChapterPageCount == at->pageCount &&
      bookmark.computedChapterProgress == at->page) {
    return true;
  }

  const float bookmarkProgress = std::clamp(bookmark.percentage, 0.0f, 1.0f);
  return bookmarkProgress + bookmarkProgressEpsilon >= at->pageRange.start &&
         bookmarkProgress - bookmarkProgressEpsilon <= at->pageRange.end;
}

// Set by onLeaving() when the reader is about to be replaced; one reader exists at a time.
std::atomic<bool> readerLeaving{false};

}  // namespace

bool EpubReaderActivity::leavingReader() { return readerLeaving.load(std::memory_order_relaxed); }

EpubReaderActivity::~EpubReaderActivity() {
  ImageBlock::setExtractor(nullptr, nullptr);
  // ActivityManager destroys activities with its RenderLock already held;
  // taking another here self-deadlocks (renderingMutex is non-recursive).
  settleOverlayRefresh();
  discardOverlayPage();               // free the overlay's page snapshot if one is held
  renderer.setRubyScale(ruby::HALF);  // other screens draw ruby at the default size
  // A radio still stopped for this book's build may start again in the next one.
  if (radioReleasedForBuild.load()) bleturner::afterPaint();
}

// The language is known only now, after the per-book prefs went in: a book in another script
// switches to its profile, keeping what the book pinned for itself (font, size, line spacing).
void EpubReaderActivity::applyBookTextProfile() {
  if (bookSettings_.chooseTextProfile()) syncBookFonts();
  if (bookSettings_.applyTextProfile()) {
    sdFontSystem.ensureLoaded(renderer);
    syncBookFonts();  // the profile has its own Publisher Font choice and size
    LOG_DBG("ERS", "Text profile %d", static_cast<int>(bookSettings_.textProfile()));
  }
  bookSettings_.noteOpenTextProfile();
}

// Runs once per open book: on exit, or earlier when KOReader Sync frees the book first.
void EpubReaderActivity::restoreGlobalReaderSettings() {
  // Deliberately AFTER the section resets: restoring can swap the SD font, and
  // SdCardFontSystem's loadFamily fails (and clears the selection) under a
  // tight heap. With the chapter freed first, the load gets the coalesced heap
  // instead of running at the worst moment with the whole book still resident.
  if (!epub) return;
  // Re-sync the loaded SD font to the restored globals so the next
  // consumer (home UI thumbnails, TXT/XTC readers) sees a consistent state.
  if (bookSettings_.restoreGlobals(*epub)) sdFontSystem.ensureLoaded(renderer);
}

bool EpubReaderActivity::loadBook() {
  readerLeaving.store(false, std::memory_order_relaxed);
  if (ESP.getMaxAllocHeap() < 64 * 1024) {
    // Unload the fonts themselves, not just their caches: the fonts the previous screen used (the
    // cover grid's CJK titles pull in the Japanese companion) keep small tables mid-heap that a
    // cache release leaves standing, and the book's own allocations then scatter around them --
    // the chapter build started on a 21 KB block. Unloaded here, the book loads into one region
    // and onReaderEnter()'s ensureLoaded() puts the fonts back right after it.
    LOG_INF("READER", "Low heap before book load (maxAlloc=%u); releasing resident fonts", ESP.getMaxAllocHeap());
    sdFontSystem.releaseAllResidentFonts(renderer);
  }

  epub = makeUniqueNoThrow<Epub>(bookPath, "/.crosspoint");
  vocabularyMetadataBook = nullptr;
  if (!epub) {
    LOG_ERR("READER", "Failed to allocate EPUB object");
    return false;
  }

  const bool uncached = !Storage.exists((epub->getCachePath() + "/book.bin").c_str());
  // The CSS rebuild extracts each stylesheet through a 32 KB inflate window; lend it the
  // framebuffer as for a first index, so it never needs that block from a fragmented heap.
  // Publisher Font needs the CSS too, for the book's @font-face rules.
  const bool needsCss = SETTINGS.embeddedStyle != 0 || CrossPointSettings::bookFontAvailable();
  const bool cssUncached = needsCss && !epub->hasCssCache();
  if (uncached || cssUncached) {
    disableFastInitialRefresh();
    GUI.drawPopup(renderer, tr(STR_INDEXING));
  }

  bool loaded;
  {
    // Always lent, not only for a first index: a protected book reads its encryption manifest and
    // sets up decryption on every open, each through a 32KB inflate window, and after a long
    // session the heap rarely has a free block that size. Nothing is drawn until the page renders.
    GfxRenderer::FrameBufferLoan loan(renderer);
    loaded = epub->load(true, /*skipLoadingCss=*/!needsCss);
  }
  if (loaded) {
    bookHasFonts_ = CrossPointSettings::bookFontAvailable() && BookFonts::usableIn(*epub);
    return true;
  }

  {
    // Surfaced by handleLoadFailure() as a dialog; the Epub is released below, so the reason is
    // carried out in a member.
    loadProtectionError = epub->getProtectionError();
    LOG_ERR("ERS", "Failed to load EPUB%s%s", loadProtectionError.empty() ? "" : ": ", loadProtectionError.c_str());
  }
  epub.reset();
  return false;
}

void EpubReaderActivity::onReaderEnter() {
  // Some entry screens open on Confirm press, others on release. Swallow only
  // a release that is still pending; otherwise the first real reader click vanished.
  ignoreNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  ImageBlock::clearRenderFailures();
  // Lazy image extraction: section builds only header-probe images, so the first
  // render of an image page pulls the file out of the EPUB through this hook.
  ImageBlock::setExtractor(epub.get(), [](void* ctx, const char* src, const char* dest) {
    return static_cast<Epub*>(ctx)->extractItemToFile(src, dest);
  });

  epub->setupCacheDir();
  readingPace.load(paceFilePath());

  // Per-book reader prefs: snapshot the global defaults, then pin this book's
  // saved settings if it has been opened before. Must run before orientation
  // and any font use so layout math and the SD font selection match the book.
  bookSettings_.pinPrefs(*epub);
  // Always re-sync the SD font system, even when the book's prefs match the
  // globals: SETTINGS naming a family does not guarantee the manager has it
  // loaded (a failed load elsewhere clears the manager but the name can
  // reappear via prefs/restore) -- skipping this rendered the built-in font
  // despite the settings page showing the SD family. Cheap no-op when the
  // wanted family and size are already loaded.
  sdFontSystem.ensureLoaded(renderer);

  // Configure screen orientation based on settings
  // NOTE: This affects layout math and must be applied before any render calls.
  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
  appliedOrientation = SETTINGS.orientation;

  // Smart sync moves to another device's position without asking, before the saved one is read.
  if (KOREADER_STORE.getSyncBehavior() == KOReaderSyncBehavior::SMART) writeSyncedPosition();

  bool progressLoaded = false;
  int progressSize = 0;
  HalFile f;
  if (ProgressFile::openForRead("ERS", epub->getCachePath(), f)) {
    // Fork layout: [0-5] spine/page/count, [6] vertical, [7] furigana, [8] percent,
    // [9-12] optional visible-text offset (upstream #2805, appended after the fork bytes).
    // A file stock CrossPoint wrote has the offset at [6-9] instead (see ProgressFile): read
    // as the fork layout, its low offset byte became a vertical override, and a Japanese
    // book opened once under CrossPoint then stayed horizontal for good.
    uint8_t data[ProgressFile::CHECKED_OFFSET_SIZE];
    const int dataSize = f.read(data, sizeof(data));
    progressSize = dataSize;
    const bool stockLayout = ProgressFile::isStockLayout(dataSize);
    const auto readLe32 = [&data](const int at) {
      return static_cast<uint32_t>(data[at]) | (static_cast<uint32_t>(data[at + 1]) << 8) |
             (static_cast<uint32_t>(data[at + 2]) << 16) | (static_cast<uint32_t>(data[at + 3]) << 24);
    };
    if (dataSize >= 4) {
      progressLoaded = true;
      currentSpineIndex = data[0] + (data[1] << 8);
      int page = data[2] + (data[3] << 8);
      if (page == UINT16_MAX) {
        LOG_DBG("ERS", "Ignoring stale last-page sentinel from progress cache");
        page = 0;
      }
      const int total = dataSize >= 6 ? data[4] + (data[5] << 8) : 0;
      std::optional<uint32_t> text;
      if (stockLayout && dataSize == 10) text = readLe32(6);
      if (!stockLayout && dataSize >= 13) text = readLe32(9);
      placeToOpen = PlaceToOpen::saved(page, total, text);
    }
    if (stockLayout) {
      // Stock keeps no per-book vertical or furigana choice; the overrides stay on auto.
      LOG_DBG("ERS", "Loaded stock-layout cache: spine=%d page=%d", currentSpineIndex, placeToOpen.page());
    } else if (dataSize >= 8) {
      bookSettings_.loadChoices(data[6], data[7]);
      LOG_DBG("ERS", "Loaded cache: spine=%d page=%d vertical=%d furigana=%d", currentSpineIndex, placeToOpen.page(),
              bookSettings_.verticalByte(), bookSettings_.ownFurigana());
    }
  }

  // Only a book with no saved position starts at the text reference; a reader
  // who paged back into spine 0 stays there.
  if (!progressLoaded && currentSpineIndex == 0) {
    int textSpineIndex = epub->getSpineIndexForTextReference();
    if (textSpineIndex != 0) {
      currentSpineIndex = textSpineIndex;
      LOG_DBG("ERS", "Opened for first time, navigating to text reference at index %d", textSpineIndex);
    }
  }
  if (!progressLoaded) fallbackSpineIndex_ = currentSpineIndex;

  // The book's language decides everything below. A tag that names no CJK language is checked
  // against the text once, so a Chinese EPUB tagged "en" (common in the wild) still gets its
  // dictionary, font and layout; Reader Settings' Book Language overrides either.
  bookSettings_.loadLanguage(*epub);
  bookSettings_.sniffLanguage(*epub, currentSpineIndex);
  applyLanguageState();
  applyBookTextProfile();
  restorePageGlyphSnapshot();

  places_.load(epub->getCachePath(), epub->getSpineItemsCount(), useVerticalText());
  if (ProgressFile::hasOldVerticalOffset(progressSize, useVerticalText())) {
    placeToOpen = PlaceToOpen::saved(placeToOpen.page(), placeToOpen.total(), std::nullopt);
  }
  loadCachedBookmarks();
  if (!CLIPPINGS.loadForBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), "epub")) {
    LOG_ERR("CLIP", "Failed to load clippings for %s", epub->getPath().c_str());
  }
}

ChapterPosition EpubReaderActivity::chapterPosition() const {
  if (verticalSection) return {verticalSection->currentPage, verticalSection->pageCount};
  if (section) return {section->currentPage, section->estimatedTotalPages()};
  return {placeToOpen.page(), placeToOpen.total()};
}

int EpubReaderActivity::bookPercentFor(const ChapterPosition& position) const {
  if (!epub || epub->getBookSize() == 0 || !position.hasTotal()) return 0;
  // The page index can run past the chapter's estimated total while it is still
  // building, so the fraction is clamped before the cast.
  const float fraction = epub->calculateProgress(currentSpineIndex, position.chapterFraction());
  return EpubReaderUtils::shownBookPercent(fraction * 100.0f);
}

int EpubReaderActivity::bookPercentForPage(const int spineIndex, const int page, const int pageCount) const {
  const float percent = bookTotals_.percentForPage(spineIndex, page, pageCount);
  return percent < 0.0f ? -1 : EpubReaderUtils::shownBookPercent(percent);
}

int EpubReaderActivity::bookmarkPercent(const void* ctx, const BookmarkEntry& bookmark) {
  const auto* self = static_cast<const EpubReaderActivity*>(ctx);
  return self->bookPercentForPage(bookmark.computedSpineIndex, bookmark.computedChapterProgress,
                                  bookmark.computedChapterPageCount);
}

PageRest EpubReaderActivity::pageRest() const {
  // Never waits: the render task replaces the chapter, and a page it is drawing is not at rest.
  const RenderLock lock{RenderLock::Try{}};
  return {!lock.held() || verticalLoad_.loading() || (section && section->isBuilding()), panel_.isOpen(),
          lastRenderCompleteMs};
}

void EpubReaderActivity::stepCharCount() {
  if (!wantCharCounts() || !epub) return;
  if (!idleWork_.charCountsLoaded()) {
    if (!idleWork_.loadCharCounts(*epub)) return;
    // The first page was drawn before the stored counts were read: show them.
    requestUpdate();
  }
  {
    // Never waits: the render task replaces the chapter, and a busy render already pauses counting.
    RenderLock lock{RenderLock::Try{}};
    if (!lock.held()) return;
    const uint32_t live = chapter() ? chapter()->readableChars : 0;
    if (live > 0) idleWork_.setCharCount(currentSpineIndex, live);
  }
  if (idleWork_.stepCharCount(pageRest(), epub, RENDER_MIN_FREE_HEAP, &ReaderUtils::inputHeld)) requestUpdate();
}

void EpubReaderActivity::onReaderExit() {
  if (epub) idleWork_.saveCharCounts(*epub);
  savePageGlyphSnapshot();
  bookFonts.unload(renderer);
  sdFontSystem.setGothicNeeded(renderer, false);
  saveTextSettingsIfDirty();  // a Text/Page change made with a panel still open
  // The extractor holds a raw pointer to this activity's epub; drop it before
  // the activity (and the shared_ptr) goes away.
  ImageBlock::setExtractor(nullptr, nullptr);
  discardOverlayPage();  // free the overlay's page snapshot if one is held

  // Record book completion if exiting at end-of-book (only once per book).
  const bool atEnd = currentSpineIndex > 0 && epub && currentSpineIndex >= epub->getSpineItemsCount();
  if (atEnd) {
    ReadingStatsStore::Change update;
    update.finishedPath = epub->getPath().c_str();
    READING_STATS_STORE.record(update);
  }

  // The per-page autosave already saved the page on screen, except in a chapter that is still loading.
  savePageOfUnfinishedLoad();
  // Kept so that Back still returns to a followed link when the book reopens.
  if (epub) places_.save(epub->getCachePath());
  // Left from Text Settings without coming back (sleep, Home): its result never ran.
  if (epub && followTextProfileChanges()) {
    // Text Settings freed the layout; the offset recorded then keeps the exact position.
    saveProgress(currentSpineIndex, shownPage(placeToOpen.page()), chapterPageTotal(placeToOpen.total()),
                 placeToOpen.text());
  }

  section.reset();
  dropVerticalSection();
  CLIPPINGS.unload();

  restoreGlobalReaderSettings();

  if (pendingReadFolderMove && epub) {
    const std::string srcPath = epub->getPath();
    const std::string oldCachePath = epub->getCachePath();
    const std::string dstPath = finishedbooks::freePathFor(srcPath);
    epub.reset();  // release the Epub (and any open handles) before renaming on the SD card
    finishedbooks::move(srcPath, dstPath, oldCachePath);
  } else {
    epub.reset();
  }
}

// An image page is shown immediately in BW, horizontal or vertical; refine it to grayscale only
// after the reader leaves the page idle. The render lock keeps this behind the foreground render,
// and a button press cancels the pending refinement first (cancelImageWork()).
bool EpubReaderActivity::stepImageRefine() {
  // The grays would be painted over the message; its expiry redraws the page and queues them again.
  if (bookmarks_.messageVisible() || clippings_.messageVisible() || showFontDamagedMessage) return false;
  constexpr unsigned long IMAGE_REFINE_IDLE_MS = 150;
  if (autoTurn.due()) return false;  // the page is about to go
  // The refine drives no B/W pixels: a missing mark has to be drawn first (stepVerticalBuild()).
  if (verticalChapterSeen() && earlyPage_.marksOwed()) return false;
  const uint32_t queued = imagePage_.queued();
  // Held back while a vertical chapter still builds between frames: the refine decodes the image
  // again in the heap the layout needs. It runs once the chapter is done.
  if (queued == ReaderImagePage::NONE || lastRenderCompleteMs == 0 || verticalLoad_.loading() ||
      millis() - lastRenderCompleteMs < IMAGE_REFINE_IDLE_MS) {
    return false;
  }
  uint32_t currentKey = 0;
  {
    // Never waits: the render task replaces the chapter, and a page it is drawing is not idle.
    RenderLock lock{RenderLock::Try{}};
    if (!lock.held() || !chapter()) return false;
    currentKey = imageRefineKey(shownPage(0));
  }
  if (queued != currentKey || !imagePage_.requestQueued(currentKey)) return false;
  requestUpdate();
  return true;
}

// Warms pages ahead of the reader between frames. The scan pass draws nothing (FCM scan mode
// suppresses pixels), so the displayed framebuffer is untouched. Deferred while a render/build owns the
// CPU or the heap is at the render floor. Not across chapters: the next one is not loaded.
void EpubReaderActivity::stepGlyphPrewarm() {
  RenderLock lock{RenderLock::Try{}};
  // Never ahead of input: a press or release this frame, a held key, a latched turn or a held
  // finger is handled first.
  const auto inputWaiting = [this] {
    float touchX = 0.0f;
    float touchY = 0.0f;
    return mappedInput.wasAnyPressed() || mappedInput.wasAnyReleased() || pendingManualTurn != 0 ||
           ReaderUtils::buttonContactClosed() || (gpio.hasTouch() && gpio.isTouchHeldAt(touchX, touchY));
  };
  if (lock.held() && section && !section->isBuilding() && renderer.hasFrameBuffer() && !panel_.isOpen() &&
      lastRenderCompleteMs != 0 && ESP.getFreeHeap() > RENDER_MIN_FREE_HEAP &&
      ESP.getMaxAllocHeap() > BACKGROUND_BUILD_MIN_MAX_ALLOC) {
    glyphWarm_.stepIdle(*section, currentSpineIndex, effectiveReaderFontId(), !useFurigana(), lastRenderCompleteMs,
                        CallRef<bool>(inputWaiting));
  }
}

// Translate an absolute percent into a spine index plus a normalized position
// within that spine so we can jump after the section is loaded.
void EpubReaderActivity::jumpToPercent(int percent) {
  if (!epub) {
    return;
  }

  const size_t bookSize = epub->getBookSize();
  if (bookSize == 0) {
    return;
  }

  // Normalize input to 0-100 to avoid invalid jumps.
  percent = clampPercent(percent);
  rememberJumpOrigin();
  bookFinished = false;

  // Page-based jump matching the displayed page-based progress: percent -> absolute page
  // index -> containing spine + fraction within it.
  {
    RenderLock lock(*this);
    updateBookTotals(lastViewportWidth, lastViewportHeight);
    if (bookTotals_.known()) {
      const auto place = bookTotals_.placeAtPercent(percent);
      moveTo(place.spine, PlaceToOpen::atFraction(place.fraction));
      return;
    }
  }

  // Fallback (no page model yet): convert percent into a byte-like absolute position across the spine sizes.
  // Use an overflow-safe computation: (bookSize / 100) * percent + (bookSize % 100) * percent / 100
  size_t targetSize =
      (bookSize / 100) * static_cast<size_t>(percent) + (bookSize % 100) * static_cast<size_t>(percent) / 100;
  if (percent >= 100) {
    // Ensure the final percent lands inside the last spine item.
    targetSize = bookSize - 1;
  }

  const int spineCount = epub->getSpineItemsCount();
  if (spineCount == 0) {
    return;
  }

  int targetSpineIndex = spineCount - 1;
  size_t prevCumulative = 0;

  const int found = epub->getSpineIndexForSize(targetSize);
  if (found >= 0) {
    targetSpineIndex = found;
    prevCumulative = (found > 0) ? epub->getCumulativeSpineItemSize(found - 1) : 0;
  }

  const size_t cumulative = epub->getCumulativeSpineItemSize(targetSpineIndex);
  const size_t spineSize = (cumulative > prevCumulative) ? (cumulative - prevCumulative) : 0;
  // Store a normalized position within the spine so it can be applied once loaded.
  const float fraction =
      (spineSize == 0) ? 0.0f : static_cast<float>(targetSize - prevCumulative) / static_cast<float>(spineSize);

  // Reset state so render() reloads and repositions on the target spine.
  {
    RenderLock lock(*this);
    moveTo(targetSpineIndex, PlaceToOpen::atFraction(fraction));
  }
}

// Shared by the reader menu's own result (menu.verticalOverride/furiganaOverride, always the
// unchanged state it was opened with) and the toolbar panels. -1 means "unset/no book context
// for this toggle" and is a no-op; each override only applies, and only resets the section, when
// it actually differs from the book's current effective state.
void EpubReaderActivity::applyVerticalFuriganaOverride(const int8_t verticalOverrideIn,
                                                       const int8_t furiganaOverrideIn) {
  if (!bookSettings_.isNewVerticalText(verticalOverrideIn) && !bookSettings_.isNewFurigana(furiganaOverrideIn)) return;
  // The render task reads both, and must not draw while the fonts change either.
  RenderLock lock(*this);
  if (bookSettings_.setVerticalText(verticalOverrideIn)) {
    dropSectionsKeepingPosition();
    // Forcing vertical text on a non-CJK book is the same signal the book's script covers at
    // open: the companion font follows it.
    sdFontSystem.setCjkFallbackNeeded(renderer, bookSettings_.fontScript());
    syncBookFonts();
  }
  bookSettings_.setFurigana(furiganaOverrideIn);
}

bool EpubReaderActivity::followTextProfileChanges() {
  if (!bookSettings_.textProfileVisitOpen()) return false;
  RenderLock lock(*this);  // the render task reads both overrides
  return bookSettings_.followTextProfile();
}

void EpubReaderActivity::applyLanguageOverride(const int8_t choice) {
  if (!bookSettings_.isNewLanguage(choice)) return;
  // Held across the section drop and the process-wide switches below (punctuation mode,
  // dictionary folder), so no render builds the new section with the old mode in between.
  RenderLock lock(*this);
  bookSettings_.chooseLanguage(*epub, choice);
  // The language decides direction, line breaking, dictionary folder and font, so the layout is
  // rebuilt. Cached vertical layouts bake the punctuation mode and quote forms in and are keyed by
  // font and viewport only, so a Japanese cache would serve the book now read as Chinese.
  dropSectionsKeepingPosition();
  Storage.removeDir((epub->getCachePath() + "/vsections").c_str());
  applyLanguageState();
  LOG_INF("ERS", "Book language override: %u -> %s", bookSettings_.ownLanguage(), bookSettings_.language().c_str());
}

void EpubReaderActivity::applyLanguageState() {
  // The book's language picks its dictionaries: prepare the new ones, not the old.
  idleWork_.restartForLanguage();
  bookSettings_.settleLanguage(*epub);
  // CJK books (or forced vertical text) need the proper-size companion font; plain Latin books
  // must not pay its SD load / RAM (user-reported).
  sdFontSystem.setCjkFallbackNeeded(renderer, bookSettings_.fontScript());
  syncBookFonts();
  // Word lookup reads the converted dictionary of the book's language, and traditional Chinese
  // sets its vertical punctuation differently from Japanese. Both are process-wide and decided
  // here, before any layout or lookup runs.
  selectBookDictionary(cjk::dictFolderFor(bookSettings_.language(), bookSettings_.fontScript()),
                       /*recover=*/bookSettings_.isJapanese() || bookSettings_.isChinese());
  Kinsoku::setCentredPunctuation(bookSettings_.script() == CjkScript::TraditionalChinese);
}

void EpubReaderActivity::applyProgressChange(const ProgressChangeResult& sync) {
  rememberJumpOrigin();
  // A vertical chapter still loading lands on the page its layout showed, so a page set here would be
  // lost: such a chapter is loaded again at the target, like another chapter.
  const auto verticalLoading = [this] { return verticalLoad_.loading() || verticalLoad_.finished(); };
  // Preferred path: a bookmark carrying an exact content offset. It is immune to
  // re-pagination, so resolve by content instead of trusting a page number saved under
  // possibly-different settings.
  if (sync.hasVisibleTextOffset && sync.spineIndex >= 0 && sync.spineIndex < epub->getSpineItemsCount()) {
    RenderLock lock(*this);
    placeToOpen.forgetLayout();
    // The page is a hint until the text position resolves.
    const auto target = PlaceToOpen::atText(sync.visibleTextOffset, std::max(0, sync.page), sync.totalPages);
    if (chapter() && !verticalLoading() && useVerticalText() == verticalChapterSeen() &&
        currentSpineIndex == sync.spineIndex) {
      // Already in this chapter and laid out: resolve straight away, no reload.
      const auto page = chapter()->getPageForSavedText(sync.visibleTextOffset, sync.page);
      chapter()->currentPage = page.value_or(std::max(0, sync.page));
    } else {
      // Different chapter: reload and let render() build to the offset before drawing.
      moveTo(sync.spineIndex, target);
    }
    requestUpdate();
    return;
  }

  int targetSpineIndex = sync.spineIndex;
  int targetPage = sync.page;
  int activeTotalPages = 0;
  bool cachedPageMatchesActiveSection = false;
  {
    // The render task replaces the chapter. Released before the mapping below, which reads the book.
    RenderLock lock(*this);
    activeTotalPages = chapterPageTotal(0);
    cachedPageMatchesActiveSection = chapter() && sync.totalPages > 0 && currentSpineIndex == sync.spineIndex &&
                                     sync.page >= 0 && sync.page < sync.totalPages &&
                                     activeTotalPages == sync.totalPages;
  }

  if (!cachedPageMatchesActiveSection && sync.hasSavedProgress) {
    const int totalPages = activeTotalPages > 0 ? activeTotalPages : placeToOpen.total();
    CrossPointPosition fallback =
        ProgressMapper::toCrossPoint(epub, {sync.xpath, sync.percentage}, renderer, currentSpineIndex, totalPages);
    targetSpineIndex = fallback.spineIndex;
    targetPage = fallback.pageNumber;
  }

  // Any explicit selection supersedes the session-start resume/reflow anchor,
  // including a selection that is already active.
  RenderLock lock(*this);
  placeToOpen.forgetLayout();

  if (currentSpineIndex != targetSpineIndex || !chapter() || verticalLoading()) {
    moveTo(targetSpineIndex, PlaceToOpen::atPage(targetPage));
  } else if (chapter()->currentPage != targetPage) {
    // A page saved under another layout can be past this chapter's end. A chapter that is not complete lays out the
    // rest on demand.
    const int lastPage = chapter()->mayHaveMorePages() ? targetPage : chapter()->pageCount - 1;
    chapter()->currentPage = std::max(0, std::min(targetPage, lastPage));
  }
  requestUpdate();
}

// A book whose language has hyphenation rules only as a download, read with hyphenation on.
bool EpubReaderActivity::offerHyphenationPack() {
  if (!epub || !SETTINGS.hyphenationEnabled) return false;
  const LanguageEntry* pack = hyphpacks::packFor(epub->getLanguage());
  if (pack == nullptr || hyphpacks::isInstalled(*pack) || hyphpacks::wasOffered(*pack)) return false;
  const std::string name = hyphpacks::displayName(*pack);
  char heading[64];
  snprintf(heading, sizeof(heading), tr(STR_HYPHENATION_PACK_TITLE_FORMAT), name.c_str());
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(
      renderer, mappedInput, heading, tr(STR_HYPHENATION_PACK_PROMPT), tr(STR_NOT_NOW), tr(STR_DOWNLOAD));
  if (!confirmation) {
    LOG_ERR("ERS", "OOM: hyphenation pack prompt");
    return false;
  }
  hyphpacks::markOffered(*pack);
  startActivityForResult(std::move(confirmation), [this, pack](const ActivityResult& result) {
    if (result.isCancelled || !epub) return;  // still offered on the Hyphenation row
    // The reader closes, saving its position, and the download screen reopens the book.
    auto download = makeUniqueNoThrow<HyphenationPackDownloadActivity>(renderer, mappedInput, *pack, epub->getPath());
    if (!download) {
      LOG_ERR("ERS", "OOM: hyphenation pack download");
      return;
    }
    activityManager.replaceActivity(std::move(download));
  });
  return true;
}

bool EpubReaderActivity::writeSyncedPosition() { return syncedplace::write(epub, renderer); }

int EpubReaderActivity::syncedPositionPercent() {
  CrossPointPosition mapped;
  int percent = -1;
  return syncedplace::map(epub, renderer, mapped, percent) ? percent : -1;
}

bool EpubReaderActivity::startShortcutSync() {
  // No book after a failed load (its error dialog is up): the plain Insights sync runs instead.
  return epub && KOREADER_STORE.hasCredentials() && launchKOReaderSync(/*withClockAndInsights=*/true);
}

bool EpubReaderActivity::launchKOReaderSync(const bool withClockAndInsights) {
  // Without a KOReader server, sync only sends queued plugin events. With no plugin listening there
  // is nothing to send, so stay in the reader instead of joining WiFi for nothing.
  if (!KOREADER_STORE.hasCredentials()) {
    bool pluginListening = false;
    for (uint8_t e = 0; e < static_cast<uint8_t>(pluginevents::Event::COUNT); ++e) {
      pluginListening = pluginListening || pluginevents::anySubscriber(static_cast<pluginevents::Event>(e));
    }
    if (!pluginListening) return false;
  }

  flushReaderSession();

  // Without a KOReader server the sync activity only brings the device online
  // and drains that outbox; a failed join exits back to the reader with the
  // events still queued.
  if (!KOREADER_STORE.hasCredentials()) {
    auto sync = makeUniqueNoThrow<KOReaderSyncActivity>(renderer, mappedInput, epub->getPath(), getCurrentPosition(),
                                                        SavedProgressPosition{}, "", /*pluginEventsOnly=*/true);
    if (sync) {
      activityManager.replaceActivity(std::move(sync));
    } else {
      showLowMemory();
    }
    return true;
  }

  RenderLock positionLock(*this);  // the page and its offset must not change until they are saved
  const int currentPage = shownPage(placeToOpen.page());
  const int totalPages = chapterPageTotal(placeToOpen.total());

  // Pre-compute local KO position and chapter name while Epub is still in RAM.
  // getCurrentPosition() carries the spine index, page, total, visible text offset and
  // paragraph index that KOReaderSyncActivity used to take as separate arguments.
  CrossPointPosition localPos = getCurrentPosition();
  SavedProgressPosition localKoPos;
  const int tocIdx = epub->getTocIndexForSpineIndex(currentSpineIndex);
  std::string localChapterName = (tocIdx >= 0) ? epub->getTocItem(tocIdx).title : "";
  const std::string savedEpubPath = epub->getPath();

  // Persist current position so the reader resumes at the right page on return.
  // goToReader() depends on this file, so abort the sync if the write fails.
  if (!saveProgress(currentSpineIndex, currentPage, totalPages)) {
    LOG_ERR("KOSync", "Aborting sync because current progress could not be saved");
    pendingSyncSaveError = true;
    requestUpdate();
    return true;  // acted: surfaced a save error to the user
  }
  positionLock.unlock();

  // Release Epub and Section to free ~65KB RAM for the TLS handshake.
  LOG_DBG("KOSync", "Releasing epub for sync (heap before: %u)", (unsigned)ESP.getFreeHeap());
  {
    RenderLock lock(*this);
    discardOverlayPage();
    ImageBlock::releaseRenderCache();
    // The image extractor holds a raw pointer into this epub (see onEnter);
    // clear it before the early release, mirroring onExit(), or a later image
    // render would call through a dangling context.
    ImageBlock::setExtractor(nullptr, nullptr);
    section.reset();
    dropVerticalSection();
    // Mapped here, with the sections already gone, so the mapper works at the lowest heap point
    // of the release. No rendering may run while it borrows the framebuffer.
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      localKoPos = ProgressMapper::toSavedProgress(epub, localPos);
    }
    // onReaderExit() can no longer save these once epub is gone.
    places_.save(epub->getCachePath());
    // Exit skips this once epub is gone, which would leave this book's settings in place.
    restoreGlobalReaderSettings();
    rememberBookOnceRendered();
    epub.reset();
    // Also release the resident font caches (SD font slab + advance tables -- tens of KB on a
    // Japanese book). Freeing the Epub alone leaves those pinned, fragmenting the heap so WiFi +
    // the TLS handshake dip below MIN_HEAP_FOR_TLS and OOM. The Translate Page path (same
    // handshake) already does this; the reader re-warms fonts lazily on return.
    glyphWarm_.releaseAll();
  }
  LOG_DBG("KOSync", "Epub released (heap after: %u)", (unsigned)ESP.getFreeHeap());

  auto sync = makeUniqueNoThrow<KOReaderSyncActivity>(renderer, mappedInput, savedEpubPath, localPos,
                                                      std::move(localKoPos), std::move(localChapterName));
  if (!sync) {
    LOG_ERR("KOSync", "OOM: sync activity");
    activityManager.goToReader(savedEpubPath);  // the book is released: reopen it
    return true;
  }
  if (withClockAndInsights) sync->alsoSyncClockAndInsights();
  activityManager.replaceActivity(std::move(sync));
  return true;  // acted: launched the sync activity
}

void EpubReaderActivity::applyOrientation(const uint8_t orientation) {
  // Also runs when SETTINGS already holds the new value but this layout was
  // built for the old one — that is what an external change looks like here.
  if (SETTINGS.orientation == orientation && appliedOrientation == orientation) {
    return;
  }

  {
    RenderLock lock(*this);
    dropSectionsKeepingPosition();

    // Persist the selection so the reader keeps the new orientation on next launch.
    // Already equal when an external change (the control center tile) got here first.
    if (SETTINGS.orientation != orientation) {
      SETTINGS.orientation = orientation;
      SETTINGS.saveToFile();
    }

    // Update renderer orientation to match the new logical coordinate system.
    ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
    appliedOrientation = orientation;
  }
}

bool EpubReaderActivity::isAtEndOfBook() const { return epub && currentSpineIndex >= epub->getSpineItemsCount(); }

std::string EpubReaderActivity::prepareEndOfBookCover(const int height) {
  if (!epub) return "";
  const int panelHeight = UITheme::coverThumbPixels(height);
  const std::string path = epub->getThumbBmpPath(panelHeight);
  if (FsHelpers::hasCurrentThumbBmp("ERS", path, THUMB_BMP_FORMAT)) return path;
  // The JPEG decoder wants ~52 KB free, and at the end of a book the reading font and its glyph
  // caches still hold part of that. The ticket draws in the built-in UI fonts, so lend the decode
  // the SD fonts' memory and put them back afterwards: Back returns to the last page, which must
  // draw in the font it was laid out in.
  const bool lendFonts = ESP.getFreeHeap() < END_OF_BOOK_COVER_FREE_HEAP;
  if (lendFonts) {
    LOG_INF("ERS", "Low heap for the end-of-book cover (free=%u); releasing resident fonts", ESP.getFreeHeap());
    sdFontSystem.releaseAllResidentFonts(renderer);
  }
  // A failed conversion is not recorded anywhere: the next finished book simply tries again.
  const bool made = epub->generateThumbBmp(panelHeight);
  CoverCache::invalidate(path);
  if (lendFonts) sdFontSystem.ensureLoaded(renderer);
  return made ? path : "";
}

void EpubReaderActivity::onLeaving() { readerLeaving.store(true, std::memory_order_relaxed); }

void EpubReaderActivity::moveTo(const int spineIndex, PlaceToOpen place) {
  currentSpineIndex = spineIndex;
  placeToOpen = std::move(place);
  chapterChanging.store(true, std::memory_order_release);
  section.reset();
  dropVerticalSection();
  forgetChapterFailures();
  forgetPageReadFailures();
}

bool EpubReaderActivity::saveProgress(int spineIndex, int currentPage, int pageCount,
                                      const std::optional<uint32_t> fallbackOffset) {
  // The fallback position may only mean that the saved one could not be read. Keep that file until the reader
  // moves, and report success: a sync started here can still restore the position. Vertical text and furigana
  // choices share the file, so they are saved with the next move.
  if (spineIndex == fallbackSpineIndex_ && currentPage == 0 && ProgressFile::exists(epub->getCachePath())) {
    LOG_ERR("ERS", "Saved position could not be read; keeping it");
    return true;
  }
  const uint8_t percent = static_cast<uint8_t>(pageBasedPercent(spineIndex, currentPage + 1));
  // The content offset lets the position survive re-pagination, and lets progress saved in one
  // layout (vertical or horizontal) resolve exactly in the other.
  std::optional<uint32_t> offset = spineIndex == currentSpineIndex ? visibleOffsetForPage(currentPage) : std::nullopt;
  if (!offset) offset = fallbackOffset;
  // Past the last spine item is the end-of-book screen, not a page.
  if (spineIndex >= 0 && spineIndex < epub->getSpineItemsCount()) {
    places_.noteRecentPage(spineIndex, currentPage, pageCount, bookTotals_.bookPageFor(spineIndex, currentPage + 1),
                           percent, offset);
  }
  if (!EpubReaderUtils::saveProgress(*epub, spineIndex, currentPage, pageCount, bookSettings_.verticalByte(),
                                     bookSettings_.furiganaByte(), percent, offset)) {
    return false;
  }
  // Every path that saves records it, so the render's "position unchanged" check compares against
  // what is really on the card. Otherwise a page saved by another path (the early-rendered page)
  // left the record behind, and returning to the page recorded there -- Jump Back, Recent Pages --
  // was taken for no change and not saved.
  lastSaved_ = {spineIndex, currentPage, pageCount, bookSettings_.verticalByte(), bookSettings_.furiganaByte()};
  fallbackSpineIndex_ = -1;
  return true;
}

void EpubReaderActivity::updateBookTotals(const uint16_t viewportWidth, const uint16_t viewportHeight) const {
  // The render task replaces the chapter and reads the totals for the status bar.
  RenderLock lock;
  BookPageTotals::Key key;
  key.spine = currentSpineIndex;
  key.livePages = builtPageCount(0);
  // The same number sectionPageSpan() shows. The watermark makes a half-built chapter look only as long
  // as the pages laid out so far, which shrinks the X/Y span and the whole-book percentage with it.
  key.liveTotal = chapterPageTotal(0);
  key.vertical = useVerticalText();
  key.building = verticalLoad_.loading() || (section && section->isBuilding());
  key.wantChars = wantCharCounts();
  // The change flag is taken only when everything else is up to date.
  if (bookTotals_.upToDate(key) && !idleWork_.takeCharCountsChanged()) return;

  const uint32_t liveChars = chapter() ? chapter()->readableChars : 0;
  const auto layout = [&] { return readerSpec(viewportWidth, viewportHeight); };
  const CallRef<ReaderRenderSpec> spec(layout);
  bookTotals_.update(key, {epub, renderer, idleWork_.counts(), liveChars, spec});
}

EpubReaderActivity::SectionPageSpan EpubReaderActivity::sectionPageSpan() const {
  if (!verticalSection && lookupPageHeld_) return lookupSpan_;
  const int rawPage = shownPage(0);
  // estimatedTotalPages() rather than pageCount: while a giant spine builds, pageCount is only
  // the watermark reached so far, so "page X of Y" would count against a total that keeps moving.
  const int rawCount = chapterPageTotal(0);
  if (verticalSection && verticalSection->isBuilding()) {
    // Mid-build, pageCount is only how far the slices got, and the page on screen can be the one
    // the current slice just laid out. Count against the chapter's last known length or the
    // build's estimate, whichever is longer.
    const int total = std::max({placeToOpen.total(), rawCount, rawPage + 1});
    return {std::max(rawPage + 1, 1), total};
  }
  if (rawCount <= 0) {
    // No pages laid out yet -- a chapter mid-rebuild, typically right after a vertical/horizontal
    // switch. Publishing {1, 1} here is what made the status bar read "1/1 0%" for a reader who
    // was 95% through the chapter a moment earlier. Hold the position being carried into the
    // rebuild instead; the real span replaces it as soon as the section has pages.
    if (const int total = placeToOpen.total(); total > 0) {
      return {std::clamp(placeToOpen.page() + 1, 1, total), total};
    }
    return {1, 1};  // empty chapter: one skippable page beats 65536/0
  }

  // Loud rather than silently clamped. An out-of-range page here is a real bug somewhere in the
  // positioning path, and the clamp below is what hides it from the screen.
  if (rawPage < 0 || rawPage >= rawCount) {
    LOG_ERR("ERS", "section page out of range: %d of %d (spine %d, %s)", rawPage, rawCount, currentSpineIndex,
            verticalSection ? "vertical" : "horizontal");
  }
  return {std::clamp(rawPage + 1, 1, rawCount), rawCount};
}

int EpubReaderActivity::pageBasedPercent(const int spineIndex, const int sectionPage) const {
  const int read = bookTotals_.bookPageFor(spineIndex, sectionPage);
  if (read == 0) {
    // Model unavailable (e.g. no section loaded yet) -- fall back to byte weighting.
    if (!epub || epub->getBookSize() == 0) return 0;
    return EpubReaderUtils::shownBookPercent(epub->calculateProgress(spineIndex, 0.0f) * 100.0f);
  }
  return EpubReaderUtils::shownBookPercent(bookTotals_.percentOfBookPage(read));
}

EpubReaderActivity::ChapterPageInfo EpubReaderActivity::chapterPageInfo() const {
  const auto span = sectionPageSpan();
  const int rawPageCount = span.count;
  const int sectionPage = span.page;
  const int sectionPageCount = span.count;

  // Display page numbering spans the ToC chapter, not just this spine file; book progress is
  // page-based (pages read / total pages) with byte weighting only as a bootstrap fallback.
  updateBookTotals(lastViewportWidth, lastViewportHeight);
  const int currentPage = bookTotals_.chapterPage(sectionPage);
  const int pageCount = bookTotals_.chapterPages(sectionPage);

  float bookProgress;
  if (bookTotals_.known()) {
    bookProgress = bookTotals_.bookPercent(sectionPage);
  } else {
    // sectionPage is 1-based, so the fraction is of the pages BEHIND you: page 1 of 10 is 0.0
    // through the chapter, not 0.1. Using it raw also read 100% through the chapter in the one
    // case this branch exists for, a chapter with no pages laid out yet, where the span falls
    // back to {1, 1}. Switching a book to vertical then reported 99% of the book, since spine 1
    // of 3 ends there. The reader menu has always computed it this way.
    const float sectionChapterProg =
        (rawPageCount > 0) ? (static_cast<float>(sectionPage - 1) / sectionPageCount) : 0.0f;
    bookProgress = epub->calculateProgress(currentSpineIndex, sectionChapterProg) * 100;
  }
  return {currentPage, pageCount, bookProgress};
}

int32_t EpubReaderActivity::charsReadInFile(int& file) const {
  file = -1;
  if (!chapter()) return -1;
  // Zero until the file is laid out to its end.
  const uint32_t fileChars = chapter()->readableChars;
  const uint32_t fileVisibleChars = chapter()->visibleChars;
  const auto pageOffset = visibleOffsetForPage(shownPage(-1));
  if (fileChars == 0 || fileVisibleChars == 0 || !pageOffset) return -1;
  file = currentSpineIndex;
  return static_cast<int32_t>(CharCount::countedBefore(*pageOffset, fileChars, fileVisibleChars));
}

ReaderRenderSpec EpubReaderActivity::readerSpec(const uint16_t viewportWidth, const uint16_t viewportHeight) const {
  ReaderRenderSpec spec = SETTINGS.readerRenderSpec(viewportWidth, viewportHeight);
  spec.fontId = effectiveReaderFontId();
  spec.companionFontId = sdFontSystem.borrowedReaderFontId(bookSettings_.fontScript());
  spec.furiganaEnabled = useFurigana();
  spec.generatedRubyHidden = SETTINGS.furigana == CrossPointSettings::FURIGANA_BOOK;
  spec.furiganaSize = bookSettings_.furiganaSize();
  spec.rubyScale = ruby::scaleForSize(spec.furiganaSize);
  // Drawing reads the ruby scale from the renderer; it follows the spec the pages are laid out with.
  renderer.setRubyScale(spec.rubyScale);
  spec.bookFontsSignature = bookFonts.signature();
  if (const int gothic = bookfonts::sansFont(); gothic != 0) {
    spec.bookFontsSignature = ReaderRenderSpec::mixFontKey(spec.bookFontsSignature, gothic);
  }
  int marginTop, marginRight, marginBottom, marginLeft;
  renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
  spec.rightMarginPx = static_cast<uint16_t>(std::max(0, marginRight + SETTINGS.screenMargin));
  return spec;
}

// Publisher fonts and the Gothic font follow the reader font, its size and the setting, so they are synced wherever
// those change: after every font reload, before the next layout reads readerSpec().
void EpubReaderActivity::syncBookFonts() {
  sdFontSystem.setGothicNeeded(renderer, epub && bookSettings_.fontScript() == CjkScript::Japanese);
  if (epub && SETTINGS.bookFontSelected()) {
    bookFonts.load(*epub, renderer, SETTINGS.fontPointSize, effectiveReaderFontId());
  } else {
    bookFonts.unload(renderer);
  }
}

int EpubReaderActivity::effectiveReaderFontId() const {
  // The substitution itself lives on SdCardFontSystem so the settings preview reaches the same
  // answer -- it used to ask getReaderFontId() directly and drew a Japanese book in the built-in
  // face at a size the built-in does not have, disagreeing with the page on both counts.
  return sdFontSystem.effectiveReaderFontId(bookSettings_.fontScript());
}

// The TOC entry the reader is in: the chapter file's first entry, advanced past each later entry of the
// same file whose anchor lies on or before the current page (sections within one file).
int EpubReaderActivity::currentTocIndex() const {
  if (!epub) return -1;
  // The render task replaces and builds the chapter.
  RenderLock lock;
  const int first = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (first < 0 || !chapter()) return first;
  const int currentPage = shownPage(0);
  // Bounds the TOC reads for a book with one huge file of many sections.
  static constexpr int MAX_SECTIONS_SCANNED = 64;
  const int last = std::min(epub->getTocItemsCount(), first + 1 + MAX_SECTIONS_SCANNED);
  // The later entries of this file, then all their pages in one pass over the anchor table.
  std::vector<int> tocIndices;
  std::vector<std::string> anchors;
  tocIndices.reserve(8);
  anchors.reserve(8);
  for (int i = first + 1; i < last; i++) {
    auto item = epub->getTocItem(i);
    if (item.spineIndex != currentSpineIndex) break;
    if (item.anchor.empty()) continue;
    tocIndices.push_back(i);
    anchors.push_back(std::move(item.anchor));
  }
  if (anchors.empty()) return first;
  std::vector<int> pages;
  chapter()->findAnchorPages(anchors, pages);
  int best = first;
  for (size_t i = 0; i < pages.size(); i++) {
    if (pages[i] < 0) continue;
    if (pages[i] > currentPage) break;
    best = tocIndices[i];
  }
  return best;
}

std::string EpubReaderActivity::currentChapterTitle() const {
  if (!epub) return "";
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex != -1) {
    return epub->getTocItem(tocIndex).title;
  }
  return tr(STR_UNNAMED);
}

void EpubReaderActivity::navigateToHref(const std::string& hrefStr, const bool savePosition) {
  if (!epub) return;
  bookFinished = false;

  std::string anchor;
  const auto hashPos = hrefStr.find('#');
  if (hashPos != std::string::npos && hashPos + 1 < hrefStr.size()) {
    anchor = hrefStr.substr(hashPos + 1);
  }

  // Check for same-file anchor reference (#anchor only)
  bool sameFile = !hrefStr.empty() && hrefStr[0] == '#';

  int targetSpineIndex;
  if (sameFile) {
    targetSpineIndex = currentSpineIndex;
  } else {
    targetSpineIndex = epub->resolveHrefToSpineIndex(hrefStr);
  }

  if (targetSpineIndex < 0) {
    LOG_DBG("ERS", "Could not resolve href: %s", hrefStr.c_str());
    return;
  }

  {
    RenderLock lock(*this);
    if (savePosition) {
      // A child screen (menu, footnote list) may have released the section;
      // placeToOpen then holds the page it was on.
      const int page = shownPage(placeToOpen.page());
      places_.pushLink({currentSpineIndex, page, chapter() ? visibleOffsetForPage(page) : placeToOpen.text()});
    }
    moveTo(targetSpineIndex, PlaceToOpen::atLink(std::move(anchor)));
  }
  requestUpdate();
  LOG_DBG("ERS", "Navigated to spine %d for href: %s", targetSpineIndex, hrefStr.c_str());
}

void EpubReaderActivity::restoreSavedPosition() {
  const auto link = places_.popLink();
  if (!link) return;

  {
    RenderLock lock(*this);
    moveTo(link->spineIndex, PlaceToOpen::saved(link->page, /*total=*/0, link->text));
  }
  requestUpdate();
}

void EpubReaderActivity::rememberJumpOrigin() {
  bookFinished = false;  // reading on after the app that took the end of the book
  // Past the last spine item is the end-of-book screen, not a page to return to.
  if (!epub || currentSpineIndex < 0 || currentSpineIndex >= epub->getSpineItemsCount()) return;
  RenderLock lock(*this);  // the render task re-faults the section's page slot
  const ChapterPosition position = chapterPosition();
  ReaderPlaces::JumpOrigin origin;
  origin.spineIndex = currentSpineIndex;
  origin.page = std::max(0, position.pageIndex);
  origin.totalPages = position.totalPages;
  origin.bookPercent = bookPercentFor(position);
  // The content offset survives re-pagination; a child screen may have released the section,
  // leaving the one in placeToOpen.
  if (chapter()) {
    origin.visibleTextOffset = visibleOffsetForPage(origin.page);
  } else {
    origin.visibleTextOffset = placeToOpen.text();
  }
  places_.setJumpOrigin(origin);
}

void EpubReaderActivity::jumpBack() {
  ProgressChangeResult target;
  // Records the current page as the new origin, so Jump Back toggles between the two.
  if (places_.jumpBackTarget(target)) applyProgressChange(target);
}

void EpubReaderActivity::goToRecentPage(const int index) {
  ProgressChangeResult target;
  // Also records the page left as Jump Back's origin.
  if (places_.recentPageTarget(index, target)) applyProgressChange(target);
}

void EpubReaderActivity::prepareForSleep() {
  ReaderActivity::prepareForSleep();
  if (!epub || !KOREADER_STORE.getSyncOnSleep() || !KOREADER_STORE.hasCredentials()) return;
  // Sync On Sleep runs after this activity is gone, so hand over the position now.
  // ActivityManager already holds the render lock here.
  CrossPointPosition position = getCurrentPosition();
  if (isAtEndOfBook() && epub->getSpineItemsCount() > 0) {
    // The finished screen sits one past the last chapter, which has no size or XPath.
    // Hand over the end of the last chapter instead.
    position = {epub->getSpineItemsCount() - 1, 1, 2};
    position.hasResolvedSpineIndex = true;
  } else if (position.pageNumber < 0) {
    LOG_INF("ERS", "Sync on sleep skipped: chapter still being laid out");
    return;
  }
  syncEngine::noteSleepBook(epub->getPath(), position);
}

void EpubReaderActivity::loadCachedBookmarks() {
  if (!epub) {
    bookmarks_.clear();
    return;
  }

  bookmarks_.load(epub->getPath());
  updateBookmarkFlag();
}

bool EpubReaderActivity::addBookmark() {
  // No wait on a chapter still loading: it has no page to mark.
  if (!epub || !chapterSeen()) return false;
  int currentPage;
  int pageCount;
  {
    RenderLock lock(*this);
    if (!chapter()) return false;
    pageCount = chapterPageTotal(0);
    currentPage = shownPage(0);
    LOG_DBG("ERS", "Toggle bookmark at spine %d, page %d", currentSpineIndex, currentPage);
    // The toolbar's page snapshot (48 KB) is retaken by the re-render below; drop it now so
    // resolving the position can inflate the chapter (32 KB window).
    discardOverlayPage();
  }

  const BookmarkedPage at{currentSpineIndex, currentPage, pageCount,
                          getPageProgressRange(epub, currentSpineIndex, currentPage, pageCount)};
  const BookmarkMatch match{&at, &bookmarkMatchesProgress};
  if (!bookmarks_.readyToChange(epub->getPath(), &match)) {
    requestUpdate();
    return true;
  }
  SavedProgressPosition progress = ProgressMapper::toSavedProgress(epub, getCurrentPosition());

  if (!bookmarks_.removeMatching(match)) {
    std::string pageText;
    std::optional<uint32_t> offset;
    {
      RenderLock lock(*this);  // one lock, so that the text and its offset are from the same layout
      pageText = currentPageText();
      offset = visibleOffsetForPage(currentPage);
    }
    BookmarkEntry entry;
    entry.percentage = progress.percentage;
    entry.xpath = progress.xpath;
    entry.summary = BookmarkUtil::sanitizeBookmarkSummary(pageText);
    entry.computedSpineIndex = currentSpineIndex;
    entry.computedChapterPageCount = pageCount;
    entry.computedChapterProgress = currentPage;
    // The exact content offset, so the bookmark lands correctly after any re-pagination.
    if (offset.has_value()) {
      entry.visibleTextOffset = *offset;
      entry.hasVisibleTextOffset = true;
    }
    bookmarks_.add(entry);
  }

  if (!bookmarks_.save(epub->getPath(), match)) {
    LOG_ERR("ERS", "Failed to save bookmarks");
  }
  requestUpdate();
  return true;
}

void EpubReaderActivity::toggleBookmarkWithMessage() {
  if (bookmarks_.messageVisible()) return;
  if (addBookmark()) bookmarks_.showMessage();
  requestUpdate();
}

void EpubReaderActivity::updateBookmarkFlag() {
  // The render task replaces the chapter. On the main loop, released before the page range, which
  // can read the book, unless the caller holds the lock.
  RenderLock lock;
  if (!chapter() || !epub || bookmarks_.empty()) {
    bookmarks_.clearPageFlag();
    return;
  }
  const int page = shownPage(0);
  const int pageCount = chapterPageTotal(0);
  lock.unlock();
  const BookmarkedPage at{currentSpineIndex, page, pageCount,
                          getPageProgressRange(epub, currentSpineIndex, page, pageCount)};
  bookmarks_.updatePageFlag({&at, &bookmarkMatchesProgress});
}

ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Epub;
  if (epub) {
    snprintf(info.title, sizeof(info.title), "%s", epub->getTitle().c_str());
    info.spineIndex = currentSpineIndex;
  }
  // The render task replaces the chapter. Sleep and leaving the book call this from the main loop.
  RenderLock lock;
  // With the section released (reader left from the chapter list), the saved position stands in.
  const ChapterPosition position = chapterPosition();
  if (chapter() || position.hasTotal()) {
    info.currentPage = position.displayPage();
    info.totalPages = position.totalPages;
    // A vertical chapter still laying out has a partial total, which would overstate progress.
    if (epub && epub->getBookSize() > 0 && position.hasTotal() && !verticalLoad_.loading()) {
      info.progressPercent = bookPercentFor(position);
      // 100 only on the last page of a fully laid-out chapter: rounding must not
      // report a long book finished early. Without the section that is unknown.
      const bool lastPage = chapterLaidOut() && currentSpineIndex == epub->getSpineItemsCount() - 1 &&
                            position.displayPage() >= position.totalPages;
      const float chapterEnd = static_cast<float>(position.displayPage()) / static_cast<float>(position.totalPages);
      const int endPct = static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterEnd) * 100.0f);
      info.endProgressPercent = lastPage ? 100 : std::clamp(endPct, 0, 99);
    }
  }
  // Past the last page there is no chapter to measure, nor before the reader draws it again after an app was there.
  if (isAtEndOfBook() || (bookFinished && !chapter())) info.progressPercent = info.endProgressPercent = 100;
  return info;
}

float EpubReaderActivity::textProgress() const {
  if (isAtEndOfBook()) return 1.0f;
  // chapterPosition() answers for the vertical and the horizontal section alike.
  const ChapterPosition position = chapterPosition();
  if (!epub || !chapter() || !position.hasTotal() || epub->getBookSize() == 0) return -1.0f;
  // A vertical chapter's page count covers only the pages laid out so far while it builds, which
  // would put the page on screen near the chapter's end.
  if (verticalSection && verticalLoad_.loading()) return -1.0f;
  return epub->calculateProgress(currentSpineIndex, position.chapterFraction());
}

int EpubReaderActivity::getProgressBasisPoints() const {
  const float progress = textProgress();
  if (progress < 0.0f) return getProgressPercent() * 100;
  return std::clamp(static_cast<int>(progress * 10000.0f + 0.5f), 0, 10000);
}

std::optional<uint32_t> EpubReaderActivity::visibleOffsetForPage(const int page) const {
  // A layout in progress is read through its own file handle (vertical) or page table (horizontal).
  RenderLock lock;
  if (verticalSection && showsAnchorPreview() && page == verticalSection->currentPage) return placeToOpen.text();
  if (page < 0 || page >= builtPageCount(0)) return std::nullopt;
  // The page on screen had its offset captured at load; reuse it rather than reopen the section file.
  if (section && page == section->currentPage && currentPageVisibleOffset.has_value()) return currentPageVisibleOffset;
  return chapter()->getVisibleTextOffsetForPage(page);
}

int EpubReaderActivity::shownPage(const int fallback) const { return chapter() ? chapter()->currentPage : fallback; }

int EpubReaderActivity::builtPageCount(const int fallback) const { return chapter() ? chapter()->pageCount : fallback; }

int EpubReaderActivity::chapterPageTotal(const int fallback) const {
  return chapter() ? chapter()->estimatedTotalPages() : fallback;
}

bool EpubReaderActivity::chapterLaidOut() const { return chapter() && !chapter()->mayHaveMorePages(); }

CrossPointPosition EpubReaderActivity::getCurrentPosition() const {
  RenderLock lock;  // the render task may drop the chapter
  const int currentPage = shownPage(placeToOpen.page());
  const int totalPages = chapterPageTotal(placeToOpen.total());
  std::optional<uint16_t> paragraphIndex;
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    const uint16_t paragraphPage =
        currentPage > 0 ? static_cast<uint16_t>(currentPage - 1) : static_cast<uint16_t>(currentPage);
    if (const auto pIdx = section->getParagraphIndexForPage(paragraphPage)) {
      paragraphIndex = *pIdx;
    }
  }

  CrossPointPosition localPos = {currentSpineIndex, currentPage, totalPages};
  localPos.hasResolvedSpineIndex = true;
  localPos.hasMappedPage = true;
  // Both layouts report the same offset units, so a position anchors on exact content in either.
  if (const auto offset = visibleOffsetForPage(currentPage)) {
    localPos.visibleTextOffset = *offset;
    localPos.hasVisibleTextOffset = true;
  }
  if (paragraphIndex.has_value()) {
    localPos.paragraphIndex = *paragraphIndex;
    localPos.hasParagraphIndex = true;
  }
  return localPos;
}

// The generic (StarDict) lookup row is redundant where the scan-based panel serves the book:
// always for Japanese, and for Chinese once its converted dictionary is present.
bool EpubReaderActivity::hideGenericLookup() const {
  return bookSettings_.isJapanese() || (bookSettings_.isChinese() && DictIndex::isAvailable());
}

bool EpubReaderActivity::useReversedPageTurn() const {
  // Gated on useVerticalText(), not just the toggle: that is already the authority on whether this
  // book reads right-to-left, and it refuses tategaki for a non-Japanese book. So a horizontal
  // Latin book stays normal even if the toggle is still on from a Japanese one -- which is what
  // the setting's own name promises by scoping itself to vertical text and manga.
  return SETTINGS.reversePageTurn != 0 && useVerticalText();
}

uint8_t EpubReaderActivity::readerBottomReserve(const bool verticalMode) const {
  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  // reserves space for automatic page turn indicator when no status bar or progress bar only
  const bool needsPageTurnLane =
      autoTurn.isActive() && (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight());
  // Everything actually drawn at the bottom of the screen: the status bar, plus a text lane for
  // the page-turn indicator when nothing else is using one.
  const auto drawnHeight = static_cast<uint8_t>(
      statusBarHeight + (needsPageTurnLane ? UITheme::getInstance().getMetrics().statusBarVerticalMargin : 0));
  return verticalMode ? static_cast<uint8_t>(drawnHeight + SETTINGS.screenMargin)
                      : std::max(SETTINGS.screenMargin, drawnHeight);
}
