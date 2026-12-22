#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Epub.h"
#include "FootnoteEntry.h"
#include "PagedChapter.h"
#include "ReaderRenderSpec.h"
#include "VerticalParsedText.h"

class GfxRenderer;
class HalFile;

// A vertical-text chapter, backed by an on-SD page cache.
//
// Memory model: pages are NEVER all held in RAM. On an ESP32-C3 (~220KB usable heap) a single
// real Japanese chapter (~30k characters) would need ~1.3MB of laid-out VerticalGlyphs -- the
// original hold-everything design only ever worked in the desktop emulator's 8MB heap. Instead:
//   - createSectionFile() streams: XML parse feeds paragraphs directly into layout, and each
//     batch of laid-out pages is serialized to the cache file immediately and freed.
//   - loadSectionFile() reads only the header + a per-page offset table (4 bytes/page).
//   - getPage() loads the one requested page from SD on demand into a single-page cache.
class VerticalSection final : public PagedChapter {
  std::shared_ptr<Epub> epub;
  const int spineIndex;
  GfxRenderer& renderer;
  std::string filePath;

  // File offset of each serialized page record within the cache file.
  std::vector<uint32_t> pageOffsets_;
  // File offset of the link table (the page of each link in the chapter's list), right after the
  // page index, and of the anchor table (id -> visible text offset) after it.
  uint32_t linkTableOffset_ = 0;
  uint32_t anchorTableOffset_ = 0;
  // Filled by the build's parser, written after the page index, then released.
  std::vector<std::pair<std::string, uint32_t>> buildAnchors_;

  // Single-page read cache backing getPage()'s returned pointer. Mutable because getPage() is
  // const to callers (a read) but faults the page in from SD. The pointer returned by getPage()
  // is invalidated by the next getPage() call for a different index -- all existing callers
  // fetch-and-render one page at a time, never holding two pages.
  //
  // NOT thread-safe, and the slot is shared by BOTH tasks: the render task re-faults it from
  // render()'s prewarm and image-warm tail (seconds long), the main task from the menu / word
  // lookup / bookmark paths. Faulting a page mutates this one std::vector<VerticalGlyph>, so a
  // concurrent pair of getPage() calls frees the glyph buffer under the other task -- observed
  // as a heap_caps_free panic ("target pointer is outside heap areas") on the NEXT clear().
  // Rule: main-task callers must hold a RenderLock across getPage() AND every use of its
  // result; the render task is covered by the lock it renders under.
  mutable VerticalPage loadedPage_;
  mutable int loadedPageIndex_ = -1;
  // The page for a place in the anchor table.
  std::optional<int> pageOfAnchor(uint32_t place) const;
  void readNextPageStart(HalFile& file, int pageIndex, VerticalPage& page) const;
  // Set by getPage() when its last read failed because the glyph vector could not be reserved
  // on a low heap (the on-disk record is fine). Lets the reader retry later instead of clearing
  // a valid cache. See lastReadHeapRefused().
  mutable bool lastReadHeapRefused_ = false;

  // Set by streamParseAndLayout when the layout dropped chars/glyphs on low heap. The pages that
  // made it to disk are readable (this session keeps working), but createSectionFile stamps the
  // file with version 0 so the next open sees a version mismatch and rebuilds the chapter --
  // instead of the truncation living on disk as a permanently sparse chapter.
  bool lastBuildDroppedForHeap_ = false;
  // Set when only the styled-block table was skipped. The chapter's TEXT is complete; the book's
  // own block styling is not. Kept apart from lastBuildDroppedForHeap_ because the two differ in
  // kind: this one is cosmetic and must not be reported, or cached, as lost content.
  bool lastBuildUnstyledForHeap_ = false;
  // Set by loadSectionFile when the on-disk cache carried the version-0 stale stamp (a prior
  // build dropped glyphs). If THIS build drops again, createSectionFile keeps the best-effort
  // cache valid instead of re-stamping: the drop conditions are deterministic per book, so
  // re-stamping meant a full re-index on every open, forever.
  bool rebuildingFromStale_ = false;
  // Largest block at the start of this build, reported with the stale stamp so a sparse chapter
  // says how much room it had.
  uint32_t lastBuildStartMaxAlloc_ = 0;

  // See setEarlyRenderHook().
  void (*earlyRenderFn_)(void*, const VerticalPage&, int) = nullptr;
  void* earlyRenderCtx_ = nullptr;
  int earlyRenderTargetPage_ = -1;
  // See setAnchor().
  uint32_t anchorOffset_ = UINT32_MAX;
  bool anchorPreviewOnly_ = false;
  bool anchorPageShown_ = false;
  void (*anchorPageFn_)(void*, int) = nullptr;
  uint32_t targetOffset_ = UINT32_MAX;  // see setTargetOffset()
  // See requestPageDuringBuild(). Written by the loop() task, read by the build on the
  // render task; -1 = no pending request.
  std::atomic<int> buildPageRequest_{-1};
  // See requestBuildNotice(). Set by loop(), consumed on the render task between pages so
  // the notice is drawn by the same task that draws pages -- the framebuffer has one owner.
  std::atomic<bool> buildNoticePending_{false};
  void (*buildNoticeFn_)(void*) = nullptr;
  void* buildNoticeCtx_ = nullptr;
  // See setBuildCancelHook().
  bool (*cancelFn_)(const void*) = nullptr;
  const void* cancelCtx_ = nullptr;
  bool lastBuildCancelled_ = false;

  // The state of a build in progress (see startBuild()): what streamParseAndLayout() once held
  // on the stack, kept between buildSomeMore() slices. Null when no build is running.
  struct BuildContext;
  std::unique_ptr<BuildContext> build_;
  bool finishBuild(bool parseOk);

 public:
  // Both out of line: BuildContext is only complete in the .cpp. The destructor abandons a build
  // that is still running.
  explicit VerticalSection(const std::shared_ptr<Epub>& epub, int spineIndex, GfxRenderer& renderer);
  ~VerticalSection();

  // Early-first-render hook: when set, createSectionFile() invokes fn(ctx, page, pageIndex)
  // once, right after the page with index targetPage has been laid out and written to the
  // cache -- letting the reader show the user's page a couple of seconds into a whole-chapter
  // build (~17s for a 431-page book) while the remaining pages keep building. Fires for text
  // pages only: an image page would pay its multi-second decode in the middle of the build.
  // Silent background builds simply never set the hook. Function pointer + ctx, not
  // std::function, per the platform binary/heap rules.
  void setEarlyRenderHook(void* ctx, void (*fn)(void*, const VerticalPage&, int), int targetPage) {
    earlyRenderCtx_ = ctx;
    earlyRenderFn_ = fn;
    earlyRenderTargetPage_ = targetPage;
  }

  // Starts a page at the chapter text offset `offset` (UINT32_MAX: no anchor) on the next
  // startBuild() only. Until the build reaches it, page requests wait; then `pageFn` (same ctx
  // as the early-render hook) gets the real anchor page index and moves pending requests from
  // the early target estimate onto it. With previewOnly, the build skips the text before the anchor, draws the
  // anchor page through the early-render hook at the target index, and stops: a quick first
  // page, before the full build lays out the same page again. `pageShown`: the preview drew its page.
  void setAnchor(uint32_t offset, bool previewOnly, void (*pageFn)(void*, int), bool pageShown = false) {
    anchorOffset_ = offset;
    anchorPreviewOnly_ = previewOnly;
    anchorPageShown_ = pageShown;
    anchorPageFn_ = pageFn;
  }

  // Finds the page holding the chapter text offset `offset` while the next startBuild() lays out
  // normally. Until then page requests wait, and `pageFn` gets the page as in setAnchor(). It is not
  // called when the last page holds the offset without starting at it: only a later page would show that.
  void setTargetOffset(uint32_t offset, void (*pageFn)(void*, int)) {
    targetOffset_ = offset;
    anchorPageFn_ = pageFn;
  }

  // Mid-build page turns: the reader's loop() task records the page the user wants while a
  // build is still running on the render task; the build serves it through the early-render
  // hook as soon as that page exists (immediately via cache read-back if it is already
  // written, otherwise the moment it is laid out). Latest request wins -- rapid presses
  // collapse to the final target.
  void requestPageDuringBuild(int pageIndex) { buildPageRequest_.store(pageIndex, std::memory_order_relaxed); }

  // Ask the active build to draw feedback at its next page boundary. Used when a backward turn,
  // menu, or lookup must wait for the render lock the build owns.
  void requestBuildNotice() { buildNoticePending_.store(true, std::memory_order_relaxed); }
  bool buildNoticePending() const { return buildNoticePending_.load(std::memory_order_relaxed); }

  // Draws the loading notice; invoked between pages on the render task. See requestBuildNotice().
  void setBuildNoticeHook(void* ctx, void (*fn)(void*)) {
    buildNoticePending_.store(false, std::memory_order_relaxed);
    buildNoticeCtx_ = ctx;
    buildNoticeFn_ = fn;
  }

  // Cooperative cancellation, polled once per laid-out page (~60ms apart). For SPECULATIVE
  // builds only -- a build the reader is waiting on must never be cancelled, so the foreground
  // path leaves this unset. A cancelled build writes no cache file at all: the partial layout is
  // discarded rather than persisted, so the next attempt starts clean.
  void setBuildCancelHook(const void* ctx, bool (*fn)(const void*)) {
    cancelCtx_ = ctx;
    cancelFn_ = fn;
  }
  // True when the last createSectionFile() returned false because the cancel hook fired, as
  // opposed to a real failure. Lets a speculative caller back off quietly instead of logging.
  bool lastBuildCancelled() const { return lastBuildCancelled_; }

  // furiganaEnabled is part of the cache key: the column gap only has to clear ruby when ruby is
  // drawn, so turning furigana off tightens the columns and the chapter must be re-laid out.
  // retryDegraded: the foreground open may discard a best-effort cache for a rebuild (see
  // degradedPath()); probes and background warms leave it alone.
  // The same spec the horizontal Section takes. Vertical reads fontId, the viewport,
  // lineSpacingLevel, furiganaEnabled and characterSpacing from it; all five are the cache key.
  bool loadSectionFile(const ReaderRenderSpec& spec, bool retryDegraded = false);
  // A whole chapter in one call: startBuild(), then buildSomeMore() until it is done.
  bool createSectionFile(const ReaderRenderSpec& spec);

  // Incremental build, so the reader stays responsive while a chapter is laid out. startBuild()
  // extracts the chapter and sets up the layout and parser; each buildSomeMore() parses for up to
  // maxMillis (0: to the end) and finalizes the cache once the chapter is done. Between slices,
  // pageCount is the pages written so far and getPage() reads them back from the open build.
  // The early-render and mid-build page-request hooks fire inside slices, as before.
  enum class BuildStep : uint8_t { InProgress, Done, Failed };
  bool startBuild(const ReaderRenderSpec& spec);
  // `yieldNow`, when given, is polled during the slice; true ends it early (input is waiting).
  BuildStep buildSomeMore(uint32_t maxMillis, bool (*yieldNow)() = nullptr);
  bool isBuilding() const override { return static_cast<bool>(build_); }
  // There are no partial files here: a build that is cut short saves nothing.
  bool mayHaveMorePages() const override { return isBuilding(); }
  // The running build lost its file, so its next step fails.
  bool buildBroken() const;
  // Total pages: exact once built, estimated from the HTML parsed so far while building.
  uint16_t estimatedTotalPages() const override;
  // Drops a running build and its partial file; the next load rebuilds the chapter.
  void abandonBuild();
  // abandonBuild(), keeping one page it already wrote. The page is read back after the build's
  // parser and buffers are freed, so a heap the build had exhausted can still hold it. False when
  // the page was not written or could not be read.
  bool abandonBuildKeepingPage(int pageIndex, VerticalPage& page);
  // The page a mid-build turn asked for and the build has not served yet, or -1.
  int pendingPageRequest() const { return buildPageRequest_.load(std::memory_order_relaxed); }
  // The page for a place saved as a text offset and a page number. An image page has the offset of the
  // text page after it, so `savedPage` wins while it still starts at the offset.
  std::optional<int> getPageForSavedText(uint32_t offset, int savedPage) const;
  // Frees the single-page read cache (getPage()); the next getPage() reads the page again.
  void releasePageCache() const {
    loadedPage_ = VerticalPage();  // move-assigning an empty page frees its buffers
    loadedPageIndex_ = -1;
  }
  bool clearCache() const;
  // Sidecar marking the cache as a best-effort low-heap build; holds lastLoadMaxAlloc_ of that open.
  // One try at loadSectionFile(). cardFailed is set when the card failed, so the file itself may be fine.
  bool readSectionFile(const ReaderRenderSpec& spec, bool retryDegraded, bool& cardFailed);
  std::string degradedPath() const { return filePath + ".deg"; }
  // The chapter may miss text: this build dropped some on a low heap, or a best-effort cache was loaded.
  bool textMayBeIncomplete() const;
  static constexpr uint32_t DEGRADED_RETRY_MARGIN = 16 * 1024;
  uint32_t lastLoadMaxAlloc_ = 0;  // largest free block when the cache load that preceded a build ran

  // Position of a page's first character within the chapter's visible character data, in the
  // same units Section::getVisibleTextOffsetForPage() reports -- which is what makes a reading
  // position portable between the two layouts. See VerticalPage::visibleTextOffset.
  //
  // Read straight from the page record on SD (its first field). No table is held in RAM and
  // none is written: the reverse lookup binary-searches the page records through the offset
  // table that loadSectionFile already keeps, which costs ~9 four-byte reads on a 500-page
  // chapter and, unlike a second index, nothing at all during the build -- where this layout
  // is already fighting for every contiguous KB.
  std::optional<uint32_t> getVisibleTextOffsetForPage(int page) const override;

  // The page holding `offset`: the last page whose own offset is <= it. nullopt if the chapter
  // has no pages or the records cannot be read.
  // preferFirstAtOffset: of several pages starting exactly at `offset` (image pages add no
  // characters, so they share the start of the text page after them), the first instead.
  std::optional<int> getPageForVisibleTextOffset(uint32_t offset, bool preferFirstAtOffset = false) const override;

  // The page holding the element with this id (a TOC or footnote target), through the anchor table
  // written after the page index. nullopt if the chapter has no such anchor.
  std::optional<int> findAnchor(const std::string& anchor) const override;
  // findAnchor() for several ids in one pass over the anchor table: pages[i] is the page of
  // anchors[i], or -1 if the chapter has no such anchor.
  void findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const override;
  // The chapter's links with the page each starts on, as Section::loadSectionFootnotes(). False, and an
  // empty list, while the chapter is still being laid out or when the list could not be read now.
  bool loadSectionFootnotes(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) const override;
  const VerticalPage* getPage() const;
  const VerticalPage* getPage(int pageIndex) const;
  // True when the most recent getPage() returned nullptr only because the page's glyph vector
  // could not be reserved on a low heap -- the cache is valid; retry, do not clear it.
  bool lastReadHeapRefused() const { return lastReadHeapRefused_; }
};
