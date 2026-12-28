#pragma once
#include <Epub.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <Epub/blocks/ImageBlock.h>
#include <HalMemory.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "AutoPageTurn.h"
#include "BookPageTotals.h"
#include "BookmarkEntry.h"
#include "ChapterPosition.h"
#include "ClipSelectionActivity.h"
#include "EarlyPage.h"
#include "EpubReaderMenuActivity.h"
#include "LinkNoteTitle.h"
#include "NextChapterBuild.h"
#include "PageTapText.h"
#include "PlaceToOpen.h"
#include "ProgressMapper.h"
#include "ReaderActivity.h"
#include "ReaderBookSettings.h"
#include "ReaderBookmarks.h"
#include "ReaderClippings.h"
#include "ReaderControlRows.h"
#include "ReaderGlyphWarm.h"
#include "ReaderGrayPass.h"
#include "ReaderIdleWork.h"
#include "ReaderImagePage.h"
#include "ReaderImageWarm.h"
#include "ReaderMenuCursor.h"
#include "ReaderPageLinks.h"
#include "ReaderPanelControls.h"
#include "ReaderPanelState.h"
#include "ReaderPlaces.h"
#include "ReaderToolbarUi.h"
#include "RenderYield.h"
#include "SavedVerticalTextCheck.h"
#include "SectionBuildPolicy.h"
#include "VerticalChapterLoad.h"
#include "components/OptionPopup.h"
#include "util/SentenceMining.h"

namespace ReaderUtils {
struct TouchPageTurn;
}

class EpubReaderActivity final : public ReaderActivity {
  std::shared_ptr<Epub> epub;
  std::unique_ptr<Section> section GUARDED_BY_RENDER_LOCK = nullptr;
  std::unique_ptr<VerticalSection> verticalSection GUARDED_BY_RENDER_LOCK = nullptr;
  // The open chapter in either direction, null when none is. At most one of the two is open.
  PagedChapter* chapter() const NEEDS_RENDER_LOCK {
    if (verticalSection) return verticalSection.get();
    return section.get();
  }
  // Which chapter is open, without the render lock: the render task can drop or replace it right after. Only
  // to choose a path; code that then uses the chapter takes the lock and looks again.
  bool chapterSeen() const NO_LOCK_CHECK { return section || verticalSection; }
  bool horizontalChapterSeen() const NO_LOCK_CHECK { return section != nullptr; }
  bool verticalChapterSeen() const NO_LOCK_CHECK { return verticalSection != nullptr; }
  // Runs use(section) while a vertical chapter loads, without the render lock: the layout can hold that for
  // seconds. dropVerticalSection() waits until it is done. False when no chapter is loading.
  template <typename Use>
  bool withLoadingChapter(Use&& use) {
    return verticalLoad_.whileLoading([&]() NO_LOCK_CHECK {
      if (verticalSection) use(*verticalSection);
    });
  }
  // Position in the active layout (vertical or horizontal); `fallback` when no chapter is loaded.
  int shownPage(int fallback) const NEEDS_RENDER_LOCK;
  // Pages laid out so far; while a horizontal chapter builds, only up to its build watermark.
  int builtPageCount(int fallback) const NEEDS_RENDER_LOCK;
  // The chapter's page total: estimated while the chapter builds, exact otherwise.
  int chapterPageTotal(int fallback) const NEEDS_RENDER_LOCK;
  // Every page of the loaded chapter is laid out, so its last built page is its last one.
  bool chapterLaidOut() const NEEDS_RENDER_LOCK;
  // Content offset of a page of the current chapter in the active layout; nullopt past the built pages.
  std::optional<uint32_t> visibleOffsetForPage(int page) const;
  // Saves the page on screen while a vertical chapter loads: the autosave starts once it has loaded.
  void savePageOfUnfinishedLoad() NEEDS_RENDER_LOCK;
  // Before a vertical chapter that failed to load is dropped: the next try opens the page on screen.
  void keepPageOfFailedLoad() NEEDS_RENDER_LOCK;
  // Before the vertical chapter is dropped to be loaded again: it opens on this page.
  void keepVerticalPage(int page) NEEDS_RENDER_LOCK;
  // Before a chapter with old pages (Section::hasOldPages()) is dropped: they have other page numbers, so the text on
  // screen marks the place. False when there are none or the text is unknown.
  bool keepTextForOldPages(int page) NEEDS_RENDER_LOCK;
  // The page on screen is the preview drawn after a size change; currentPage is still its old number.
  bool showsAnchorPreview() const;
  // Spine index whose vertical section last failed to build (e.g. transient low-heap allocation
  // failure). Prevents an immediate automatic retry loop: without this, verticalSection.reset()
  // on failure leaves `!verticalSection` true, so the very next render() call retries the same
  // expensive build (indexing an entire chapter) again -- observed on a real device as an
  // indefinite "Indexing" popup that silently re-failed every ~12 seconds with no visible error.
  int failedVerticalSpineIndex = -1;
  // Same guard as failedVerticalSpineIndex, for horizontal-mode Section builds. Without this,
  // section.reset() on a build failure leaves `!section` true, so the next render() retries the
  // same build immediately -- observed as an indefinite "Indexing" popup on a chapter whose
  // horizontal build fails for the same reason vertical builds can (a hard-to-satisfy contiguous
  // allocation, e.g. the zip inflate window, failing under a tight/fragmented heap).
  int failedSectionSpineIndex = -1;
  // Low memory can pass, so a failed load counts only until the reader presses a page turn on the error. That
  // allows one more try.
  void forgetLoadFailure() {
    failedVerticalSpineIndex = -1;
    failedSectionSpineIndex = -1;
  }
  // After a layout change or a move to another place every kind of build may be tried again.
  void forgetChapterFailures() {
    forgetLoadFailure();
    buildPolicy_.forget();
    nextChapterBuild_.forgetFailures();
  }
  int currentSpineIndex = 0;
  // Where the next load of the current chapter lands; also the reader's place while no chapter is loaded.
  PlaceToOpen placeToOpen;

  // Snapshot of the layout-affecting settings the currently-resident section was
  // built with. The reader menu is pushed on top of this activity, so editing a
  // setting (e.g. screenMargin) never null-resets the section -- the new value
  // moves the draw origin but the cached line layout keeps the old width, so text
  // overflows one side until the book is reopened. reflowIfLayoutChanged() compares this against
  // the current settings and reflows in place on a mismatch.
  // The spec the resident section was laid out with: the same struct the section caches key on,
  // so a setting that invalidates the cache file also reflows the page in place.
  ReaderRenderSpec sectionLayoutSpec;

  std::string paceFilePath() const override { return epub ? epub->getCachePath() + "/pace.bin" : std::string(); }
  // The book ships a font Publisher Font can draw with; without one the font lists leave the row out.
  bool bookHasFonts_ = false;
  ReaderBookSettings bookSettings_;
  void applyBookTextProfile();
  // Pins the reading settings to the book and puts the global ones back. Needs epub.
  void restoreGlobalReaderSettings();
  // Visible-codepoint offset of the page currently on screen, captured when the page is loaded
  // (Page::visibleTextOffset). Lets saveProgress persist the offset without reopening section.bin.
  std::optional<uint32_t> currentPageVisibleOffset;
  AutoPageTurn autoTurn;
  // A turn that arrived while a render was in flight (or inside the debounce
  // gap), latched instead of dropped: -1 back, +1 forward, 0 none. Holds at
  // most one turn — mashing collapses to the latest direction — and is
  // executed by loop() once the render task is idle again.
  int8_t pendingManualTurn = 0;
  bool pendingManualTurnTouch = false;
  bool pendingScreenshot = false;
  bool pendingSyncSaveError = false;
  void showPendingSyncSaveError();
  // Consecutive failed page reads. The first is read again, the next ones drop the section and lay it out
  // anew, and after MAX_PAGE_LOAD_RETRIES the reader gets a message.
  uint8_t pageLoadRetryCount = 0;
  static constexpr uint8_t MAX_PAGE_LOAD_RETRIES = 3;
  // Start of the current run of page reads refused on low heap, 0 when there is none. The chapter
  // and its cache are kept; after LOW_HEAP_READ_RETRY_MS the reader gets a message instead of more tries.
  uint32_t lowHeapReadSinceMs_ = 0;
  static constexpr uint32_t LOW_HEAP_READ_RETRY_MS = 2000;
  void forgetPageReadFailures() {
    pageLoadRetryCount = 0;
    lowHeapReadSinceMs_ = 0;
  }
  bool ignoreNextConfirmRelease = false;
  bool showFontDamagedMessage = false;
  unsigned long fontDamagedMessageTime = 0UL;
  ReaderClippings clippings_{renderer};
  ReaderBookmarks bookmarks_;
  unsigned long lastRenderCompleteMs = 0;
  // Tracks whether this book is currently removed from Recent Books by the
  // removeReadBooksFromRecents feature (set at End-of-Book, cleared if paged back in).
  bool recentsEntryRemoved = false;
  // Set when the reader is left at end-of-book and SETTINGS.moveFinishedToReadFolder is on.
  // Consumed in onExit() to relocate the finished book into /Read/.
  bool pendingReadFolderMove = false;
  // Set when a plugin app replaced the end-of-book screen. The reader is back on the last page then, and the book must
  // still count as finished until reading goes on.
  bool bookFinished = false;

  // Toolbar reader menu (SETTINGS.readerMenuStyle == READER_MENU_TOOLBAR): drawn
  // over the page instead of pushing the full-screen list menu. Select opens the
  // dock; its tools open the Contents/Text/More bottom-sheet panels or translate the page.
  using Overlay = ReaderPanelState::Panel;
  // Each dock tool's panel; Translate is an action and has none.
  static constexpr Overlay kToolPanels[] = {Overlay::Contents, Overlay::Text, Overlay::Page, Overlay::None,
                                            Overlay::More};
  static_assert(std::size(kToolPanels) == ReaderMenuCursor::kToolCount, "one panel entry per dock tool");
  static_assert(kToolPanels[ReaderMenuCursor::kTranslateTool] == Overlay::None, "Translate has no panel");
  // The Text and Page panels: control rows instead of a list.
  static bool isControlPanel(const Overlay panel) { return panel == Overlay::Text || panel == Overlay::Page; }
  bool controlPanelOpen() const { return isControlPanel(panel_.panel()); }
  // The glyph slab only while a panel is up: page text is prewarmed and never uses it, and its
  // 24KB split the heap the page and Word Lookup need; panels keep their fast redraws.
  bool wantsGlyphSlab() const override { return panel_.isOpen(); }
  ReaderPanelState panel_;
  ReaderMenuCursor cursor_;
  // Panel list navigation: a tap steps one row, a hold jumps ReaderMenuCursor::kHoldRows rows
  // in one go (a contents list runs to hundreds of chapters). One jump per hold, not a repeat -- every
  // step repaints the panel, so repeating is bounded by the e-ink refresh anyway and reads as
  // sluggish.
  static constexpr unsigned long PANEL_HOLD_MS = 1500;
  // FreeInkUI chrome + tap targets for the overlay; created when it opens,
  // released when it closes.
  std::unique_ptr<ReaderToolbarUi> toolbarUi;
  // Modal option picker over the panel (same component the Settings screens
  // use), for enum rows: font size / line spacing / alignment / orientation /
  // auto page turn. Toggle rows stay one-tap toggles, as in Settings.
  OptionPopup overlayPopup;
  // True while a clean-page snapshot (renderer.storeBwBuffer) backs the open
  // overlay, letting panel->toolbar steps restore the page without a full
  // re-render. Discarded on close / whenever the page under the overlay changes.
  bool overlayPageStored = false;
  // A build lent the framebuffer: it came back white while the panel still shows the page. Until the
  // page is drawn again, nothing may be painted straight onto it. Written by both tasks.
  std::atomic<bool> pageBufferStale{false};
  // True while a deferred overlay chrome refresh (pushOverlayRefresh) may still
  // be running on the panel. settleOverlayRefresh() must run before the
  // framebuffer is touched or another differential refresh is pushed.
  bool overlayRefreshPending = false;
  void pushOverlayRefresh();
  void settleOverlayRefresh();
  int autoTurnOption = 0;  // current auto page-turn rate index (More panel)
  std::vector<EpubReaderMenuActivity::MenuItem> moreItems;

  ReaderPageLinks pageLinks_{renderer};
  // The chapter-wide table only exists on disk once the build FINALIZES, so a visit that has to
  // build the section loads nothing at chapter open and nothing re-reads it afterwards -- the
  // whole chapter's notes silently vanish for that visit (menu entry included). Top the list up
  // wherever it is consumed instead of trusting the one load. True when the chapter or the shown
  // page has footnotes.
  bool refreshSectionFootnotesIfBuilt();

  RenderYield yield_{mappedInput};

  // After a page is fully displayed, the pictures of the pages around it are prepared for their turn.
  ReaderImageWarm imageWarm_{renderer};
  void warmNextPageImageCache(uint16_t viewportWidth, uint16_t viewportHeight) NEEDS_RENDER_LOCK;
  // Everything after a page reached the panel, vertical or horizontal: sync-error notice, panel
  // hand-off, screenshot, popups, image warm, and the toolbar redrawn over the new page.
  void finishPageRender(uint16_t viewportWidth, uint16_t viewportHeight) NEEDS_RENDER_LOCK;
  // A message over the page just shown, clear of its gray edges.
  void drawPopupOverPage(const char* message) const NEEDS_RENDER_LOCK;
  // Shared tail of both render paths: next-chapter index, neighbour-page glyph warm, progress
  // save. `vertical` selects the section type; the margins are used by the horizontal warm only.
  // Safe to call inside an async refresh window -- nothing here touches the framebuffer.
  // Except with `keptEarlyPage`: the page was already on the panel and no refresh is running.
  void runPostRenderTail(uint16_t viewportWidth, uint16_t viewportHeight, bool vertical, int marginLeft, int marginTop,
                         bool keptEarlyPage = false) NEEDS_RENDER_LOCK;
  // Viewport of the last render(), captured so loop()'s lazy partial-extension start
  // builds with IDENTICAL layout parameters to the pages already rendered (a mismatch
  // would paginate differently than the partial being extended). 0 = no render yet.
  uint16_t buildViewportWidth = 0;
  uint16_t buildViewportHeight = 0;

  // What saveProgress() last wrote: the position and the book's own vertical text and furigana choices.
  // Used to skip redundant writeAtomic calls on no-op re-renders (menu/bookmark/screenshot).
  struct SavedRecord {
    int spine = -1;
    int page = -1;
    int pageCount = -1;
    int8_t vertical = -1;
    int8_t furigana = -1;
    bool operator==(const SavedRecord&) const = default;
  };
  SavedRecord lastSaved_;
  // Where the book opened, on page 0, when no saved position was read. -1 once one is read or saved.
  int fallbackSpineIndex_ = -1;
  // Chapter title shown in the status bar, cached per spine item.
  mutable int statusTitleSpine = -1;
  mutable std::string statusTitle;

  // A horizontal page and where its text starts.
  struct PlacedPage {
    const Page& page;
    int fontId = 0;
    int marginTop = 0;
    int marginLeft = 0;
  };
  // When each step of a horizontal page render ended, for the log.
  struct PageRenderTimes {
    unsigned long start = 0;
    unsigned long prewarm = 0;
    unsigned long bwRender = 0;
    unsigned long display = 0;
  };
  void renderContents(std::unique_ptr<Page> page, int orientedMarginTop, int orientedMarginLeft,
                      bool glyphsAlreadyWarm = false, bool grayscaleRefineOnly = false) NEEDS_RENDER_LOCK;
  // The two page kinds of renderContents(), which has the glyphs loaded and the image settings applied.
  void showHorizontalImagePage(const PlacedPage& at, bool textGrays, bool refineOnly) NEEDS_RENDER_LOCK;
  void showHorizontalTextPage(const PlacedPage& at, bool textGrays, uint32_t inputStamp,
                              PageRenderTimes& times) NEEDS_RENDER_LOCK;
  // Puts a page shown without image grays into the framebuffer. True when it may have clipping highlights.
  bool drawHorizontalTextPage(const PlacedPage& at) NEEDS_RENDER_LOCK;
  // Draws one gray plane of the page.
  void drawHorizontalGrayPlane(const PlacedPage& at, bool absolute, bool withText) NEEDS_RENDER_LOCK;
  void renderStatusBar() const NEEDS_RENDER_LOCK;
  // Glyphs of the page the book closes on, kept in its cache for a faster reopen.
  void savePageGlyphSnapshot() NEEDS_RENDER_LOCK;
  void restorePageGlyphSnapshot();
  // Draws one vertical TEXT page into the framebuffer; shared by the normal render path and
  // the early-first-render hook. Does not touch the display. glyphsAlreadyWarm skips the
  // prewarm when the page's glyphs were pre-loaded during idle (see ReaderGlyphWarm).
  // imagesOnly: just the page's inline images, for their grayscale refine while the text stays B/W.
  void renderVerticalPageBody(const VerticalPage& vpage, bool glyphsAlreadyWarm = false,
                              bool imagesOnly = false) NEEDS_RENDER_LOCK;
  // Makes the page's links tappable and listable.
  void collectVerticalPageLinks(const VerticalPage& vpage) NEEDS_RENDER_LOCK;
  // Gray planes of the vertical text page over its B/W base, then the gray waveform: the text when
  // anti-aliasing is on, the inline images always. Reads the page afresh (the post-render tail's
  // warm reuses the single-page cache). Cancelled by input; controller RAM is re-synced either way.
  void renderVerticalGrayPlanes(bool withText, bool withImages) NEEDS_RENDER_LOCK;

  ReaderGrayPass grayPass_{renderer};
  ReaderImagePage imagePage_{renderer, yield_, grayPass_};
  uint32_t imageRefineKey(int page) const { return ReaderImagePage::keyFor(currentSpineIndex, page); }
  // Async B/W for a vertical page with images: the panel must accept an async refresh as the base of
  // the gray pass that follows, unless none follows.
  bool canShowImagePageAsync() const {
    return renderer.supportsAsyncRefresh() && renderer.grayscaleCapabilities().asyncBase;
  }
  // Font caches and the pages whose glyphs are in them.
  ReaderGlyphWarm glyphWarm_{renderer};
  NextChapterBuild nextChapterBuild_{renderer};
  // Direction of the most recent page turn; the idle warm follows it (forward turns warm
  // the next page, backward turns the previous one) so sustained paging in EITHER
  // direction hits a warm cache. Written by pageTurn() on the loop() task.
  std::atomic<bool> lastTurnForward_{true};
  // Early-first-render: invoked mid-build by VerticalSection the moment the reader's target
  // page is laid out (and again for every mid-build page-turn request), so text is on screen
  // seconds into a ~17s whole-chapter build and the user can keep turning pages while the
  // rest of the chapter builds.
  static void earlyRenderVerticalPageThunk(void* ctx, const VerticalPage& page, int pageIndex) NEEDS_RENDER_LOCK;
  // Loading notice for UI actions waiting behind a running build. Called between pages on the
  // render task, so it shares the framebuffer with the page render rather than racing it.
  static void buildNoticeThunk(void* ctx) NEEDS_RENDER_LOCK;
  // One slice of a vertical chapter build that render() left running; finishes it when done.
  void tickVerticalBuild() NEEDS_RENDER_LOCK;
  // The snapshot-and-chrome paint over the page in the framebuffer, with one fast refresh.
  void paintOverlayOnPage(bool firstOpen) NEEDS_RENDER_LOCK;
  // Restores the page under the chrome. True when the page is back on
  // screen; false when the caller must render the page.
  bool restorePageUnderOverlay() NEEDS_RENDER_LOCK;
  // Loop task: closes panel_ and drops toolbarUi once no render can be drawing them.
  void applyPendingOverlayClose();
  // The vertical chapter's layout: running, finished, and the page shown meanwhile.
  VerticalChapterLoad verticalLoad_;
  // For a chapter just dropped to be loaded again, still under the render lock. Until that render starts a
  // remote's turn waits: without a chapter it would skip to the next one.
  void requestChapterReload() {
    chapterChanging.store(true, std::memory_order_release);
    requestUpdate();
  }
  // Drops the vertical section with all its loading state. The only way the verticalSection member
  // may be dropped.
  void dropVerticalSection() NEEDS_RENDER_LOCK {
    verticalLoad_.drop();  // first: a turn still handing its page to the section finishes before it goes
    verticalSection.reset();
    lowHeapReadSinceMs_ = 0;
  }
  // Background-build accounting, logged when it finishes: ticks, time inside slices, wall time.
  uint32_t verticalTickCount_ = 0;
  uint32_t verticalTickBusyMs_ = 0;
  uint32_t verticalTickWallStartMs_ = 0;
  void requestVerticalBuildNotice();
  void earlyRenderVerticalPage(const VerticalPage& page, int pageIndex) NEEDS_RENDER_LOCK;
  // The page shown before the chapter is laid out.
  EarlyPage earlyPage_;
  std::optional<uint32_t> earlyPageText_;  // where the page shown last during this layout starts
  uint32_t shownHighlights_ = 0;           // ReaderClippings::drawHighlights() of the vertical page drawn last
  // False when the page could not be read: nothing was drawn, and the caller draws it as any other page.
  bool repaintEarlyPageIfNeeded() NEEDS_RENDER_LOCK;
  // The current vertical page with its status bar, without a refresh. False when it could not be read.
  bool drawVerticalPageIntoBuffer() NEEDS_RENDER_LOCK;
  // True when the page currently on the panel drew images. Overlays opened on top
  // of it need a HALF pass to scrub the charge a FAST diff leaves behind.
  bool shownPageHasImages_ = false;
  static void anchorPageThunk(void* ctx, int pageIndex) NEEDS_RENDER_LOCK;
  void silentIndexNextChapterIfNeeded(uint16_t viewportWidth, uint16_t viewportHeight) NEEDS_RENDER_LOCK;
  // fallbackOffset: the content offset to record when the page has no layout to read one from.
  bool saveProgress(int spineIndex, int currentPage, int pageCount,
                    std::optional<uint32_t> fallbackOffset = std::nullopt);
  // Pages laid out per loop() tick (background build of a large chapter). Kept small so a
  // background build chunk never noticeably delays input or a pending render.
  static constexpr int BACKGROUND_BUILD_PAGES_PER_TICK = 2;
  // Wall-clock cap on one background build tick. The tick runs on the loop task, so this is
  // also the delay it can add to handling a button press. Pages are not uniform (median ~23ms,
  // p90 ~79ms measured on device), so the page count alone does not bound it.
  static constexpr uint32_t BACKGROUND_BUILD_BUDGET_MS = 30;

  // MEMFIX-PORT: background-build heap floor; portable
  // Skip background build ticks below this free-heap floor. The parse path grows
  // word vectors of heap strings — throwing allocations that abort() on OOM under
  // -fno-exceptions (field crash: bad_alloc in ParsedText::addWord during a
  // background tick under heap pressure). The tick is deferrable work:
  // page-turn transients free up between turns and the build resumes; the render
  // path still builds the page it actually needs regardless of this floor.
  static constexpr size_t BACKGROUND_BUILD_MIN_FREE_HEAP = 32 * 1024;
  // Fragmentation floor for the same gate: a tick passed the free-heap floor at
  // 34.7 KB free but the largest block was ~11 KB, and a parse allocation inside the
  // tick aborted anyway. Free heap says how much memory exists; maxAlloc says whether
  // any single allocation can actually have it. 16 KB also keeps the advance-table
  // batch path (16 KB scratch) viable during builds.
  static constexpr size_t BACKGROUND_BUILD_MIN_MAX_ALLOC = 16 * 1024;
  // Heap admission is checked separately by the build tick.
  bool backgroundBuildWanted() const NEEDS_RENDER_LOCK;
  // Gate for a background build tick: true when the heap can take parse allocations.
  bool buildTickHeapGate();
  // True when the heap is below the floors a background build tick needs.
  static bool buildHeapBelowFloors();
  // Every build of `section` starts here: Section::startBuild() empties the font caches, so the
  // prewarmed-page claims go with them.
  bool startSectionBuild(const ReaderRenderSpec& spec,
                         const std::function<void()>& popupFn = nullptr) NEEDS_RENDER_LOCK;
  // Suspends `section`'s build. When the commit failed and no pages are left, drops the section so
  // render() lays the chapter out again rather than showing it empty. Returns whether `section` is still there.
  bool suspendSectionBuild() NEEDS_RENDER_LOCK;
  SectionBuildPolicy buildPolicy_;
  // Bluetooth page turner: every chapter build stops the radio until the chapter is built and its
  // page is shown. False: the radio still holds or is taking the heap, and the build must not run.
  std::atomic<bool> radioReleasedForBuild{false};
  bool makeRoomForChapterBuild();
  static constexpr uint32_t BUILD_ROOM_WAIT_MS = 5000;
  static constexpr uint32_t BUILD_ROOM_STEP_MS = 50;
  bool inputOverPage() const override { return panel_.isOpen() || ReaderActivity::inputOverPage(); }
  // "Connecting Bluetooth…" or "Bluetooth failed" in place of the status bar title.
  mutable LinkNoteTitle linkNoteTitle;
  // Heap floor for optional render-adjacent work (idle prewarm). Page
  // deserialization (TextBlock word vectors/strings) and glyph caching allocate
  // through throwing paths that abort() on OOM; skip deferrable work below it.
  static constexpr size_t RENDER_MIN_FREE_HEAP = 24 * 1024;
  // Below this much free heap the end-of-book cover decode borrows the SD fonts' memory: the JPEG
  // decoder asks for ~52 KB (MIN_FREE_HEAP_FOR_JPEG), and a little more leaves the ticket room.
  static constexpr uint32_t END_OF_BOOK_COVER_FREE_HEAP = 56 * 1024;
  // How many pages to keep laid out ahead of the reader for a still-building section. A page
  // turn is ~1s on e-ink and a page builds in ~30ms, so the reader can't out-click the builder
  // -- a tiny buffer is enough. The background build stops once the watermark is this far
  // ahead and resumes as the reader advances; building unbounded instead locked up input by
  // monopolizing the RenderLock. A giant single-spine book therefore never finalizes its .bin
  // in one sitting -- instant reopen comes from Section::suspendBuild() persisting the pages
  // already laid out as a partial file on exit/sleep.
  static constexpr int BUILD_WINDOW_AHEAD = 5;
  // Reopening a partial does NOT immediately restart its extension build (a whole-chapter
  // re-layout from page 0 -- minutes of background CPU + SD writes on a giant spine, wasted
  // when the reader never crosses the watermark that session). Instead loop() starts it once
  // the reader is within partialRebuildStartMargin() pages of the watermark. The rebuild lays
  // out every partial page again at ~100-150 ms each in the background, so the margin grows with
  // the partial: a quarter of it keeps the rebuild ahead of a reader turning a page a second.
  static constexpr int MIN_PARTIAL_REBUILD_START_MARGIN = BUILD_WINDOW_AHEAD;
  static constexpr int partialRebuildStartMargin(const int partialPages) {
    return partialPages / 4 > MIN_PARTIAL_REBUILD_START_MARGIN ? partialPages / 4 : MIN_PARTIAL_REBUILD_START_MARGIN;
  }
  // Show the indexing popup when an initial build must lay out more than this many pages up front
  // (a deep resume/jump into a not-yet-built section), so it isn't a silent wait. Kept independent
  // of the small look-ahead window so ordinary landings stay popup-free.
  static constexpr int BUILD_POPUP_PAGE_THRESHOLD = 20;
  // Also show the popup when first building a spine larger than this (uncompressed bytes): its
  // whole HTML must be inflated before page 1 can lay out (the giant single-spine case), which is
  // a multi-second wait. Normal chapters are well under this and stay popup-free.
  static constexpr size_t BUILD_POPUP_BYTE_THRESHOLD = 96 * 1024;
  // Deadline backstop for the predictive gates above: if the blocking build-to-target still
  // hasn't produced the landing page this long after the build started, surface the popup
  // mid-build. Builds that finish under the deadline stay popup-free.
  static constexpr unsigned long BUILD_POPUP_DEADLINE_MS = 1000;
  // True only during onEnter's blocking build-to-target phase, until the popup has been
  // drawn. Gates showBuildPopup() so the parser's popup callback (which persists into
  // background buildSomeMore chunks) can never draw over a displayed page.
  bool buildPopupPending = false;
  // Draw the indexing popup mid-build (parser image-probe callback and deadline backstop).
  void showBuildPopup();
  // Uncompressed size of the current spine item, for the popup size gate.
  size_t currentSpineBytes() const;
  // Map the cached content position into the rebuilt section (used after a
  // settings change re-paginates a chapter). Returns true if currentPage moved.
  // No-op while the section is still building or when the pagination is unchanged (plain resume).
  bool applyDeferredReposition() NEEDS_RENDER_LOCK;
  // Every move to a page that is not loaded: unloads the current one, and the next render loads
  // spineIndex and lands on `place`, which replaces any target still open. Needs a render
  // request.
  void moveTo(int spineIndex, PlaceToOpen place = {}) NEEDS_RENDER_LOCK;
  // Followed links, Jump Back and Recent Pages.
  ReaderPlaces places_;
  SavedVerticalTextCheck savedVerticalText_;
  // Makes the page on screen the place Jump Back returns to.
  void rememberJumpOrigin();
  void jumpBack();
  // The place picked in the Recent Pages popup, for onReaderMenuConfirm(); 0 is the newest.
  int pendingRecentPageIndex = -1;
  void goToRecentPage(int index);
  // Jump to a percentage of the book (0-100), mapping it to spine and page.
  void jumpToPercent(int percent) override;
  bool writeSyncedPosition() override;
  int syncedPositionPercent() override;
  bool offerHyphenationPack() override;
  // unusableInstalled: the card has a dictionary, but vertical text cannot use it.
  void offerDictionaryDownload(bool unusableInstalled = false);
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action);
  // Live section position, or the values cached before a child screen
  // released the section.
  ChapterPosition chapterPosition() const NEEDS_RENDER_LOCK;
  int bookPercentFor(const ChapterPosition& position) const;
  // Book percentage of a page in a chapter, on the status bar's page model; -1 without one.
  int bookPercentForPage(int spineIndex, int page, int pageCount) const;
  static int bookmarkPercent(const void* ctx, const BookmarkEntry& bookmark);
  // Opens the reader menu for the current position (short-press Confirm)
  void openReaderMenu();
  void openBookmarks(bool reopenMenuOnCancel);
#if FREEINK_CAP_TOUCH
  bool onTapZoneAction(tap_zones::Action action) override;
#endif
  // Toolbar reader menu (see Overlay above).
  bool usesToolbarMenu() const;
  // The toolbar and its panels are UI drawn over the page: on a gray-UI panel
  // their frames go out as 16-level images like any other screen's. Begun when
  // the chrome is painted, ended once that paint has been pushed.
  bool overlayGrayFrame = false;
  // The page on screen went out with a grayscale pass (images or AA text).
  bool pageShownWithGrays = false;
  void endOverlayGrayFrame();
  void openOverlay(Overlay target);
  void closeOverlayToPage();
  void storeOverlayPage();
  void discardOverlayPage();
  void handleOverlayInput();
  // The option picker over a panel.
  void handleOverlayPopupInput();
  // The touch handlers return true when the frame is used up and the buttons must not be checked.
  bool handleToolbarTouch(const ReaderToolbarUi::Routed& routed);
  void handleToolbarButtons();
  struct PanelRows;
  PanelRows currentPanelRows() const;
  bool handlePanelTouch(const ReaderToolbarUi::Routed& routed, const PanelRows& rows);
  void handlePanelButtons(const PanelRows& rows);
  void activatePanelRow(const PanelRows& rows);
  void pagePanelList(const PanelRows& rows, int direction);
  // Left/Right on a row: changes a Page value or flips a Text toggle. On any other row it opens the
  // next or previous panel.
  void changeRowOrPanel(const PanelRows& rows, bool nextPanel);
  void movePanelCursor(int count, bool pressedUp, bool pressedDown);
  void dismissPanel();
  void scrubToSpine(int target);
  void redrawOverlay();
  void renderOverlay() NEEDS_RENDER_LOCK;
  std::string currentChapterTitle() const;
  int currentTocIndex() const;
  // What a lookup screen needs from the book: the card's book fields, and where the word is for
  // vocabulary history. `pageIndex` is 0-based in the current chapter.
  sentencemining::BookContext lookupContext(std::string nextPageText, std::string language, int pageIndex);
  // The book's series, read once for vocabulary history; for the Epub it was read from.
  std::unique_ptr<Epub::SyncMetadata> vocabularyMetadata;
  const Epub* vocabularyMetadataBook = nullptr;
  using TextControl = panelcontrols::Control;
  // Which control panel is open; only for controlPanelOpen().
  panelcontrols::Panel controlPanel() const { return controlPanel(panel_.panel()); }
  static panelcontrols::Panel controlPanel(const Overlay panel) {
    return panel == Overlay::Text ? panelcontrols::Panel::Text : panelcontrols::Panel::Page;
  }
  panelcontrols::Book panelBook() const;
  // The values in effect, which the Page panel shows and a draft starts from.
  panelcontrols::PageValues pageValues() const;
  // What the input handlers need to know about the open panel's rows. Read once per input frame: a
  // row's action can change the panel.
  struct PanelRows {
    TextControl textCtl[panelcontrols::kMaxControls] = {};  // Text and Page panels only
    int textCount = 0;
    int count = 0;
    int pageRows = 1;
  };
  ReaderControlRows controlRows_;
  // A Text or Page change applied live but not yet written to the SD card: written once the
  // panel closes, not on every step.
  bool textSettingsDirty = false;
  // Relayouts requested by the loop task vs. those render() has taken up. The settings document is
  // not written while one is owed or its vertical build runs: both would hold the heap at once.
  std::atomic<uint32_t> relayoutsRequested_{0};
  std::atomic<uint32_t> relayoutsTaken_{0};
  bool canSaveTextSettings() const;
  void saveTextSettingsIfDirty();
  // option >= 0: the tapped option cell (a stepper's 0 = smaller, 1 = larger); otherwise step
  // the value by `step` (a tap on the row's label, or a button on a Text toggle).
  void changeTextControl(TextControl control, int option, int step);
  panelcontrols::PageDraft pageDraft_;
  void stepPageDraft(TextControl control, int step);
  void applyPageDraft();
  void showSizePopup();
  void showFuriganaSizePopup();
  void showFontPopup();
  void openTextSettings(bool returnToPanel);
  // The text on the page on screen, empty for an image-only page.
  std::string currentPageText();
  // Dock tools: Contents, Text, Page and More open their panel; Translate runs straight away.
  void openTool(int tool);
  // Closes the overlay and runs an action that leaves the page (a screen, a popup, a dialog).
  void runOverlayLeafAction(EpubReaderMenuActivity::MenuAction action);
  // Persist + re-paginate + re-render under the open panel (live preview).
  void applyTextSettingLive();
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  void stepFontSize(int direction);
#endif
  void paintOverlayPopup();
  // Persist the reader text settings, (re)load the selected SD font, and
  // re-paginate the current chapter so changes apply without re-opening the book.
  void applyReaderTextSettings(bool persist = true);
  // More panel rows.
  void buildMoreActions();
  std::string moreRowName(int row) const;
  std::string moreRowValue(int row) const;
  void activateMoreRow(int row);
  void openFootnoteSelect(bool reopenMenuOnCancel);
  // initialX/Y selects the word there; dragX/Y (a lookup handle's press) keeps following the finger.
  void startClipSelection(int initialX = -1, int initialY = -1, int dragX = -1, int dragY = -1);
  // Result of a word-lookup panel: a drag on its word handles opens clip selection there.
  void onLookupPanelResult(const ActivityResult& result);
  // What the reader chose in clip selection. `vertical`: the selection came from a vertical page.
  void onClipSelectionResult(const ClippingSource& source, bool vertical, const ActivityResult& result);
  // False, with a redraw requested, until a render has set the viewport a clipping is anchored to.
  bool canAnchorClipping();
  // Top and left edge of the page text, screen margin included.
  void clippingMargins(int& top, int& left) const;
  // Page `page` of the chapter for ReaderClippings, with the current settings.
  ClippingPage clippingPage(int page, uint16_t pageCount) const;
  ClippingSource clippingSource(uint16_t pageNumber, uint16_t pageCount) const;
  // True when (x, y) is on or near a word of the page on screen; a margin is not.
  // reach: how far around text still counts, in half lines (1 = the usual half line).
  // unknown: set when the page could not be checked in time (it is still drawing); returns false then.
  bool textAtPoint(int x, int y, int reach = 1, bool* unknown = nullptr);
  // Whether a highlight or clipping covers this point of the page.
  bool onClipping(int x, int y);
  PageTapText tapText_;
  // Vertical pages: the same selection over character cells (ClipSelectionActivity, vertical form).
  void startVerticalClipSelection(int initialX, int initialY, int dragX, int dragY);
  void drawVerticalClippingHighlights(const VerticalPage& vpage, int orientedMarginTop,
                                      int orientedMarginLeft) NEEDS_RENDER_LOCK;
  // The shown page as clippings are matched with it.
  ClippingPage horizontalClippingPage() const NEEDS_RENDER_LOCK;
  ClippingPage verticalClippingPage() const NEEDS_RENDER_LOCK;
  // Whether the shown page now has other highlights or another bookmark mark than it was drawn with.
  bool verticalHighlightsChanged() const NEEDS_RENDER_LOCK;
  bool bookmarkMarkChanged();
  void openClippings();
  void applyProgressChange(const ProgressChangeResult& progress);
  unsigned long confirmLongPressThreshold() const;
  // pageOnScreen: the framebuffer still holds the reader page, so the vertical word-lookup panel
  // can draw its cursor straight onto it instead of paying for a page repaint first. False when
  // something else was on screen (the reader menu).
  // lookupAtX/Y: screen point of a long press on a word. -1 opens ordinary word
  // selection; a point selects that word and shows its definition immediately.
  void openDictionaryWordSelect(bool pageOnScreen, int lookupAtX = -1, int lookupAtY = -1,
                                const std::string& lookupText = {});
  // Returns true if sync acted (launched, or surfaced a save error); false if it was a no-op
  // because no KOReader credentials are stored.
  bool launchKOReaderSync(bool withClockAndInsights = false);
  bool startShortcutSync() override;
  bool startProgressSync() override { return epub && launchKOReaderSync(); }
  void stopAutoPageTurn() override { autoTurn.stop(); }
  void applyOrientation(uint8_t orientation);
  void toggleAutoPageTurn(uint8_t selectedPageTurnOption);
  // True when the reader moved (or, mid-build, when the page was requested).
  bool pageTurn(bool isForwardTurn) override;
  bool turnWhileLoading(bool isForwardTurn);
  // To the next chapter, or back to the start of this one and then to the one before. Only the sign
  // of amount counts.
  bool skipPages(int amount) override;
  void interruptBackgroundWork() override { yield_.inputArrived(); }
  void loadCachedBookmarks();
  // Toggles the bookmark on the shown page. False when there is no page to mark, so no message to show;
  // true also when the bookmarks could not be read, for the failure message.
  bool addBookmark();
  // Adds or removes the page's bookmark and shows the message; ignored while a message is up.
  void toggleBookmarkWithMessage();
  void toggleBookmarkInToolbar();
  void updateBookmarkFlag();

  // Footnote navigation
  void navigateToHref(const std::string& href, bool savePosition = false);
  // Opens at the note with target `href`, else at the one nearest the page. False when there is nothing to show.
  bool openFootnotesPanel(const char* href = nullptr);
  // Opens the footnotes, or goes back to the reference when a footnote is open.
  void toggleFootnotes();
  void openWordLookupPanel(bool pageOnScreen, int lookupAtX = -1, int lookupAtY = -1,
                           const std::string& selectionText = "");
  // The next page's opening characters as lookup context (and, when asked, the longer mining
  // tail); returns their paragraph. Callers hold the render lock (getPage() re-faults the slot).
  uint32_t verticalLookupTail(std::string& lookupTail, std::string* miningTail) NEEDS_RENDER_LOCK;
  // The next page's opening characters, flattened as initFromPage() flattens a page.
  void horizontalLookupTail(int pageIndex, std::string& lookupTail, std::string& miningTail);
  // The page on screen as Word Lookup's panel would scan it.
  static bool fillLookupScan(void* ctx, int page, WordSelectionScan& scan) NEEDS_RENDER_LOCK;
  // Dictionary indexes, Word Lookup's page scan and character counts, made while the reader rests on
  // a page. Each step gets a new pageRest().
  ReaderIdleWork idleWork_{mappedInput};
  PageRest pageRest() const;
  // Footnotes and translation float over the page. Picked from the reader menu, the framebuffer
  // still holds the menu, so they wait for render() to put the page back first: render() sets
  // panelPageReady once the page is drawn, and the next readerLoop() opens the panel.
  enum class PanelAfterRender : uint8_t { None, Footnotes, Translation };
  std::atomic<PanelAfterRender> panelAfterRender{PanelAfterRender::None};
  std::atomic<bool> panelPageReady{false};
  void openPanelAfterRender(PanelAfterRender panel);
  void openTranslationPanel();
  // Opens the translation panel on the given text, releasing the section first (see the .cpp).
  void openTranslationFor(std::string text, StrId title);
  // A selection to translate instead of the page; consumed by openTranslationPanel() once the
  // page has been repainted without the selection UI.
  std::string pendingTranslationText;
  // Repaints the current page, vertical or horizontal (body + status bar), for the word-lookup
  // panel's select view, which owns no page of its own -- a VerticalPage copy would cost ~15KB,
  // the same headroom the scan and the dictionary caches need. Called from the panel's render(),
  // i.e. under the render lock, which is what the section's shared single-page slot requires.
  static bool repaintPageForPanelThunk(void* ctx) NEEDS_RENDER_LOCK;
  bool repaintPageForPanel() NEEDS_RENDER_LOCK;
  // A copy of the last text-page body, either direction (PSRAM boards only), so closing a lookup or clip
  // panel puts the page back without laying it out again. Used only while armed: a panel opened
  // from that page, with nothing on it changed since.
  HalMemory::PsramBuffer pageSnapshot_;
  int pageSnapshotSpine_ = -1;
  int pageSnapshotPage_ = -1;
  uint32_t pageSnapshotSignature_ = 0;
  bool pageSnapshotArmed_ = false;
  uint32_t pageSnapshotSignature() const;
  int pageSnapshotIndex() const NEEDS_RENDER_LOCK;
  void savePageSnapshot() NEEDS_RENDER_LOCK;
  bool restorePageSnapshot() NEEDS_RENDER_LOCK;
  void invalidatePageSnapshot() {
    pageSnapshotSpine_ = -1;
    pageSnapshotArmed_ = false;
  }
  // The page a lookup opened during a vertical build took with it when the build was dropped;
  // the panel repaints from it until it closes. Empty otherwise.
  VerticalPage lookupPage_;
  bool lookupPageHeld_ = false;
  // Page numbers across the ToC chapter and the book. Mutable so the const render path can refresh them.
  mutable BookPageTotals bookTotals_;
  void updateBookTotals(uint16_t viewportWidth, uint16_t viewportHeight) const;
  // Page within the loaded section, 1-based, with that section's page count. Clamped, because a
  // section whose currentPage is briefly out of range must not reach the UI: a mode switch drops
  // both sections and render() repositions afterwards, and anything drawn in between was showing
  // the raw value.
  struct SectionPageSpan {
    int page;
    int count;
  };
  SectionPageSpan sectionPageSpan() const NEEDS_RENDER_LOCK;
  // Page of the ToC chapter (1-based), its page count, and book progress in percent, as the
  // status bar and the toolbar show them.
  struct ChapterPageInfo {
    int page;
    int count;
    float bookPercent;
  };
  ChapterPageInfo chapterPageInfo() const NEEDS_RENDER_LOCK;
  // The status bar's span when a lookup dropped the vertical build; see lookupPage_.
  SectionPageSpan lookupSpan_{1, 1};
  int pageBasedPercent(int spineIndex, int sectionPage) const;  // sectionPage is 1-based
  void stepCharCount();
  CharCount statusBarCharCount(uint8_t mode) const NEEDS_RENDER_LOCK;
  mutable uint16_t lastViewportWidth = 0;
  mutable uint16_t lastViewportHeight = 0;
  // The font the book is actually laid out and rendered in. Normally the user's selection;
  // when that font can't carry the book's PRIMARY script (built-in or Latin font with a
  // Japanese book, CJK-only font with a Latin book), the loaded companion font substitutes so
  // measurement and the vertical engine's font-adaptive positioning all derive from one font
  // that really contains the glyphs -- per-glyph fallback stays only for rare stragglers.
  int effectiveReaderFontId() const;
  // The horizontal layout spec for THIS book. SETTINGS.readerRenderSpec() knows only the
  // global store; two fields are per-book and have to be applied on top of it -- the
  // substituted font, and the furigana toggle's override. Both are cache-key fields, so a spec
  // built without them silently fails every parameter check and rebuilds the chapter. Build
  // every horizontal spec through here rather than repeating the fixups at each call site.
  ReaderRenderSpec readerSpec(uint16_t viewportWidth, uint16_t viewportHeight) const;
  void syncBookFonts();
  void restoreSavedPosition();
  bool useVerticalText() const { return bookSettings_.useVerticalText(); }
  // True when page turning should be reversed for this book: the toggle is on AND this book
  // actually reads right-to-left (vertical text). A horizontal Latin book is never reversed, even
  // with the toggle left on from a Japanese one.
  bool useReversedPageTurn() const;
  // Space kept clear below the text, in addition to the panel's own bezel.
  //
  // Horizontal follows upstream: the status bar and the reader's margin describe the same strip,
  // so the larger of the two wins. Vertical ADDS them, because tategaki puts ink past its last
  // row by design -- the row's own ink hang, and 。/、 set past the line end (burasage). Measured
  // at 6px on a 29px cell, against a default margin that max() collapses to nothing whenever the
  // status bar is taller (~24px with a clock), which would drop that ink onto the clock.
  uint8_t readerBottomReserve(bool verticalMode) const;

  bool useFurigana() const { return bookSettings_.useFurigana(); }
  // Everything that follows from the book's language: its script, the companion font, the
  // dictionary folder and the vertical punctuation mode. Run at open and on an override.
  void applyLanguageState();
  bool hideGenericLookup() const;
  void applyVerticalFuriganaOverride(int8_t verticalOverrideIn, int8_t furiganaOverrideIn);
  // After Text Settings, see ReaderBookSettings::followTextProfile().
  bool followTextProfileChanges();
  // Book Language from Reader Settings: re-tags the book and rebuilds the layout for it.
  void applyLanguageOverride(int8_t choice);
  // Drops the loaded chapter and keeps the reading position in placeToOpen, for a chapter that may come
  // back in a different layout. Failed builds and Word Lookup set placeToOpen themselves.
  void dropSectionsKeepingPosition();

  bool drawClippingHighlights(const Page& page, int fontId, int orientedMarginTop,
                              int orientedMarginLeft) const NEEDS_RENDER_LOCK;
  // The orientation the current layout was built for. The control center's
  // orientation tile can move SETTINGS.orientation while this reader sits on
  // the activity stack, and Pop restores it without onEnter(), so the drift has
  // to be noticed here rather than assumed away.
  uint8_t appliedOrientation = 0;
  // Coalescing state for orientation changes. The control-centre tile steps one orientation at a
  // time, so portrait->landscape passes through an intermediate, and reflowing per step means a
  // full chapter repagination per step. Wait for the setting to hold still, then reflow once.
  uint8_t pendingOrientation = 0xFF;  // 0xFF = nothing pending
  uint32_t pendingOrientationSinceMs = 0;
  // Comfortably longer than a multi-step gesture, and negligible against the repagination it
  // saves (seconds to tens of seconds on a long chapter).
  static constexpr uint32_t kOrientationSettleMs = 400;

  // Modal shown when a protected book refuses to open (loan expired /
  // date unverified); OK exits, "Sync time" (when offered) verifies the
  // clock over Wi-Fi and reopens the book.
  OptionPopup loadFailurePopup;
  // Protection error captured by loadBook() for handleLoadFailure(); the
  // failed Epub itself does not outlive loadBook().
  std::string loadProtectionError;

  bool loadBook() override;
  bool hasBook() const override { return epub != nullptr; }
  std::string getBookTitle() const override { return epub ? epub->getTitle() : ""; }
  std::string getBookAuthor() const override { return epub ? epub->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return epub ? epub->getThumbBmpPath() : ""; }
  std::string prepareEndOfBookCover(int height) override;
  // The language the book is read as (override, tag or sniff), so stats and sentence mining file
  // a sniffed Chinese book under zh, not under its wrong tag.
  const char* getBookLanguage() const override {
    if (!epub) return nullptr;
    return bookSettings_.language().empty() ? epub->getLanguage().c_str() : bookSettings_.language().c_str();
  }
  void onReaderEnter() override;
  void onReaderExit() NEEDS_RENDER_LOCK override;
  void onLeaving() override;
  // True once this reader is about to be replaced. From any task.
  static bool leavingReader();
  void readerLoop() override;
  // The background work of one loop tick, ahead of the input handling. True when a rotation or an image refine ended
  // the tick. Each step decides for itself when to wait: for the render lock, for input, for heap, or while an overlay
  // is open.
  bool runBackgroundWork();
  // Starts the radio again after a chapter build, and repaints the page when the remote's note changed.
  void stepRemote();
  bool stepOrientation();
  bool stepImageRefine();
  void stepGlyphPrewarm();
  // Starts the build that extends a partly loaded horizontal chapter.
  void stepPartialExtension();
  // Runs tickVerticalBuild() while no input waits and the render lock is free.
  void stepVerticalBuild();
  // Lays out the next pages of a horizontal chapter.
  void stepSectionBuild();
  void stepParkedBuild();
  // A button press ends the image warm and drops the pending refine.
  void cancelImageWork();
  // Updates Recent Books and the pending move to /Read/ when the end of the book is reached or left.
  void trackFinishedBook(bool atEndOfBook);
  // The input steps of one loop tick, in the order readerLoop() calls them. The order decides what a press or touch
  // means. A step that returns true ended the tick; it also ends after each step that returns nothing.
  bool stepAutoPageTurn(bool rtlBook);
  bool handleConfirmLongPress();
  bool handleHomeButtonAction();
  // A long touch on a word or a clipping.
  bool handleTouchLongPress(bool atEndOfBook, bool tapLooksUp);
  // A tap on a link or a word. Sets tapUnanswered when the page could not be checked in time.
  bool followTappedLink();
  bool handlePageTap(bool atEndOfBook, bool tapLooksUp, bool rtlBook, bool& tapUnanswered);
  // Confirm, or a tap in the menu zone.
  void handleMenuRequest(bool touchMenu);
  // Power and side button actions for clippings and footnotes, and the Home button action for footnotes.
  bool handleShortcutButtons(bool endOfBookMenuOpen);
  // Plays the presses that waited in pendingManualTurn.
  void playQueuedTurns(bool buildServingTurns);
  // A new page turn press, tap, swipe or tilt: turn, chapter skip, rotation, or a place in the queue.
  void handlePageTurn(const ReaderUtils::TouchPageTurn& touch, bool turnGuardActive);
  bool isAtEndOfBook() const override;
  void onReturnFromEndOfBook() override;
  void onEndOfBookReplaced() override;
  bool handleLoadFailure() override;
  bool handleLoadFailureInput() override;
  // Wi-Fi join + SNTP for a loan whose date could not be verified, then a
  // clean re-open of the book.
  void beginLoanTimeSync();
  int getProgressBasisPoints() const NEEDS_RENDER_LOCK override;
  bool hasTextProgress() const NEEDS_RENDER_LOCK override { return textProgress() >= 0.0f; }
  int32_t charsReadInFile(int& file) const NEEDS_RENDER_LOCK override;
  // Character counts feed the status bar's count and its time left (the reading speed).
  static bool wantCharCounts() {
    return SETTINGS.statusBarCharCount != CrossPointSettings::CHAR_COUNT_HIDE ||
           SETTINGS.statusBarTimeLeft != CrossPointSettings::TIME_LEFT_HIDE;
  }
  // Book progress (0-1) at the top of the page on screen, by share of text; -1 while unknown.
  float textProgress() const NEEDS_RENDER_LOCK;

 public:
  explicit EpubReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                              bool allowFastInitialRefresh)
      : ReaderActivity("EpubReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  // Defined out of line: it settles a pending overlay refresh and drops the overlay's page
  // snapshot, so the activity cannot be destroyed with the framebuffer half-painted.
  ~EpubReaderActivity() override;
  void prepareForSleep() override;
  void render(RenderLock&& lock) NEEDS_RENDER_LOCK override;
  // Does the overlay work the loop task handed over. True when that is all this render has to do.
  bool paintOwedOverlay() NEEDS_RENDER_LOCK;
  // Drops the open chapter, keeping the position, when its layout settings changed. True when that was a
  // vertical chapter.
  bool reflowIfLayoutChanged(const ReaderRenderSpec& renderSpec) NEEDS_RENDER_LOCK;
  // The two page paths of render(): load the chapter if needed, draw the page, then the work after it.
  void renderVerticalPage(uint16_t viewportWidth, uint16_t viewportHeight, int orientedMarginLeft,
                          int orientedMarginTop, bool reflowingInPlace) NEEDS_RENDER_LOCK;
  void renderHorizontalPage(const ReaderRenderSpec& renderSpec, int orientedMarginTop,
                            int orientedMarginLeft) NEEDS_RENDER_LOCK;
  // True when the page drawn during the chapter build stays on screen and this render is over.
  bool keepEarlyPage(bool stillBuilding) NEEDS_RENDER_LOCK;
  // What drawing a vertical page already put on the panel.
  struct ShownVerticalPage {
    bool picturesShown = false;   // a page with pictures is on the panel; a text page is still to be shown
    bool refreshRunning = false;  // its B/W refresh is still running: wait after the tail
    bool refineOnly = false;      // only the grays of the page on screen were added: this render is over
  };
  // Draws a page that is one picture and starts its refresh.
  ShownVerticalPage drawVerticalImagePage(const VerticalPage& vpage, uint16_t viewportWidth, uint16_t viewportHeight,
                                          int orientedMarginLeft, int orientedMarginTop) NEEDS_RENDER_LOCK;
  // Draws a text page; one with pictures in the text also starts its refresh.
  ShownVerticalPage drawVerticalTextPage(const VerticalPage& vpage) NEEDS_RENDER_LOCK;
  // Puts a page without pictures on the panel (one with pictures is already there), then runs the work
  // after it.
  void presentVerticalPage(const ShownVerticalPage& shown, uint16_t viewportWidth,
                           uint16_t viewportHeight) NEEDS_RENDER_LOCK;
  // A message in place of the page, with the status bar.
  void showChapterNotice(const char* text) NEEDS_RENDER_LOCK;
  // The page could not be read: tries again, then lays the chapter out anew, and shows an error when that
  // does not help.
  void handleVerticalPageReadFailure() NEEDS_RENDER_LOCK;
  void handleHorizontalPageReadFailure(bool lowHeap) NEEDS_RENDER_LOCK;
  // Their common part: frees memory or reads the page once more, or gives up. False when the saved pages
  // are damaged and have to be laid out again. canReadAgain: false when a second read cannot help.
  bool keepChapterAfterFailedRead(bool lowHeap, bool canReadAgain) NEEDS_RENDER_LOCK;
  // The message for a page that still cannot be read.
  void giveUpOnPage(bool lowHeap) NEEDS_RENDER_LOCK;
  // Loads or builds the current vertical chapter and puts it on placeToOpen. False when this render is
  // over: the load failed, the reader is leaving, or the page is on screen and the rest of the chapter
  // follows between frames.
  bool loadVerticalChapter(uint16_t viewportWidth, uint16_t viewportHeight, bool finishedBetweenFrames,
                           bool reflowingInPlace) NEEDS_RENDER_LOCK;
  // Its steps. openVerticalSection(): false without memory for the section.
  bool openVerticalSection() NEEDS_RENDER_LOCK;
  // Lays the chapter out until the page to open is on screen. False as in loadVerticalChapter().
  bool buildVerticalChapter(uint16_t viewportWidth, uint16_t viewportHeight, bool reflowingInPlace) NEEDS_RENDER_LOCK;
  // Lays out and shows only the page that starts at the saved text. False when the reader is leaving.
  bool previewAnchoredPage(uint16_t viewportWidth, uint16_t viewportHeight) NEEDS_RENDER_LOCK;
  // Lays out until the page to open has been drawn, and briefly the page after it. earlyTarget: that page,
  // -1 to lay out the whole chapter.
  VerticalSection::BuildStep layOutUntilPageShown(uint16_t viewportWidth, uint16_t viewportHeight,
                                                  int earlyTarget) NEEDS_RENDER_LOCK;
  void placeVerticalPage() NEEDS_RENDER_LOCK;
  // Places a chapter that finished between frames ahead of the render that would, so a turn counts from its page.
  void placeFinishedChapter() NEEDS_RENDER_LOCK;
  // Loads the current horizontal chapter, or builds it up to the page to open, and puts it on
  // placeToOpen. False when the load failed and the error is already on screen.
  bool loadHorizontalChapter(const ReaderRenderSpec& renderSpec) NEEDS_RENDER_LOCK;
  // The part of loadHorizontalChapter() that runs without a complete cache. `textTarget`: lay out until
  // this text has a page. `textPastPartial`: a partial cache ends before the text to open.
  // Leaves a partial cache as it is when that already has the page. False as in loadHorizontalChapter().
  bool buildHorizontalChapter(const ReaderRenderSpec& renderSpec, std::optional<uint32_t> textTarget,
                              bool textPastPartial) NEEDS_RENDER_LOCK;
  // The steps of both. openHorizontalSection(): false without memory for the section.
  bool openHorizontalSection() NEEDS_RENDER_LOCK;
  // Moves placeToOpen into the pages of the loaded cache.
  void settlePlaceInCache(bool textPastPartial) NEEDS_RENDER_LOCK;
  // A new layout failed or was refused: opens the pages it was to replace. False when there were none, or only a part
  // of the chapter's, which may not hold the place to open.
  bool reopenOldPages(const ReaderRenderSpec& renderSpec) NEEDS_RENDER_LOCK;
  bool reopenOldVerticalPages(const ReaderRenderSpec& renderSpec) NEEDS_RENDER_LOCK;
  // The page of the element with this id in the open chapter.
  std::optional<int> pageOfLink(const PagedChapter& laidOut, const std::string& id) const;
  void placeHorizontalPage(std::optional<uint32_t> textTarget) NEEDS_RENDER_LOCK;
  bool buildWholeHorizontalChapter(const ReaderRenderSpec& renderSpec) NEEDS_RENDER_LOCK;
  // Lays out just enough to show the page to open; loop() builds the rest behind it.
  bool buildToLandingPage(const ReaderRenderSpec& renderSpec, std::optional<uint32_t> textTarget, bool anchorJump,
                          int target) NEEDS_RENDER_LOCK;
  bool landingBuildIsSlow(bool anchorJump, int target) const NEEDS_RENDER_LOCK;
  // Builds the open horizontal chapter on until section->currentPage exists, or clamps it to the last
  // page. False as in loadHorizontalChapter().
  bool layOutPageToShow(const ReaderRenderSpec& renderSpec) NEEDS_RENDER_LOCK;
  // layOutPageToShow() failed. After a turn the reader goes back to lastReadable, the last page there was before it;
  // the next forward turn tries again. Shows `message`, or the page load error.
  void giveUpLayingOutPage(int lastReadable, const char* message = nullptr) NEEDS_RENDER_LOCK;
  // Pages for the next build step towards `page`. After a failure only the missing ones, so a later page that
  // cannot be laid out does not cost this one.
  int buildStepTo(int page) const NEEDS_RENDER_LOCK;
  // Set by giveUpLayingOutPage() on the render task: the loop drops the turns queued behind the failed one.
  std::atomic<bool> dropQueuedTurns_{false};
  // The chapter could not be built; `message` replaces the default text.
  void showBuildError(const char* message = nullptr);
  // The chapter failed earlier in this visit, or there is no memory to open it.
  void showPageLoadError() NEEDS_RENDER_LOCK;
  // Full CPU speed + fast loop ticks while a section build runs: at the low-power
  // frequency a giant chapter's background rebuild stretches from ~40s to many
  // minutes, so the reader exits before it can finalize and the next open restarts
  // it from page 0. Reverts to normal power behavior the moment the build finishes,
  // and while the build is heap-paused (no work is happening, so spinning at full
  // speed would only burn battery; the paused gate still retries every loop pass).
  // Only for a build that stepSectionBuild() advances: after a failed background build the
  // next one parks (isBuilding() stays true, no step runs), so keying only on isBuilding()
  // would spin at full clock indefinitely while idle on a page and block idle light-sleep.
  // A first-open build needs it only until its look-ahead window is laid out.
  bool skipLoopDelay() NEEDS_RENDER_LOCK override {
    // A vertical chapter build left running by render() advances one slice per loop pass: no delay
    // between passes, or the chapter takes several times as long to finish.
    // A lookup prescan runs in slices too; idle pacing would stretch a 2 s scan to minutes.
    return panel_.isOpen() || verticalLoad_.loading() || idleWork_.lookupScanRunning() ||
           (backgroundBuildWanted() && !buildPolicy_.paused() &&
            (section->isPartial() || static_cast<int>(section->pageCount) < section->currentPage + BUILD_WINDOW_AHEAD));
  }
  bool supportsRemoteShortcuts() const override { return true; }
  bool remoteShortcut(RemoteShortcut shortcut) override;
  // Auto page turn is reading without input, so it must not trip the sleep timeout. An open toolbar
  // panel pauses it.
  bool preventAutoSleep() override { return autoTurn.keepsDeviceAwake(!panel_.isOpen()); }
  ScreenshotInfo getScreenshotInfo() const override;
  CrossPointPosition getCurrentPosition() const;
};
