#pragma once
#include <HalPowerManager.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ChapterHtml.h"
#include "ChapterSource.h"
#include "Epub.h"
#include "FootnoteEntry.h"
#include "OldChapterPages.h"
#include "PageCountEstimate.h"
#include "PagedChapter.h"
#include "ReaderRenderSpec.h"

class Page;
class GfxRenderer;
class ChapterHtmlSlimParser;
class CssParser;

class Section final : public PagedChapter {
  std::shared_ptr<Epub> epub;
  const int spineIndex;
  GfxRenderer& renderer;
  std::string filePath;
  OldChapterPages oldPages_{filePath};
  HalFile file;
  // One try at loadSectionFile(). cardFailed is set when the card failed, so the file itself may be fine.
  bool readSectionFile(const ReaderRenderSpec& spec, bool retryDegraded, bool& cardFailed);
  uint32_t lastLoadMaxAlloc_ = 0;  // for a best_effort_mark

  void writeSectionFileHeader(const ReaderRenderSpec& spec);
  uint32_t onPageComplete(std::unique_ptr<Page> page);

  // Page-offset table entry, kept in RAM while an incremental build is running so
  // already-built pages can be located in the partially-written .bin.
  struct PageLutEntry {
    uint32_t fileOffset;
    uint16_t paragraphIndex;
    uint16_t listItemIndex;
    uint32_t visibleTextOffset;
  };
  // Held only while an incremental build is in progress (see startBuild). Carries the
  // live parser plus the strings it references (the parser stores them by reference)
  // and the in-RAM page-offset table. The table is a deque so it grows in small chunks: a vector
  // doubling past 1024 pages needs 24 KB contiguous, and a failed allocation aborts. The deque
  // (like the parser's anchor list) takes one ~0.5 KB node as soon as the build starts.
  struct BuildContext {
    ChapterHtml html;                       // before the parser, which holds the file open
    chapter_source::ChapterRules cssRules;  // before the parser, which reads them
    std::unique_ptr<ChapterHtmlSlimParser> parser;
    std::deque<PageLutEntry> lut;
    std::string contentBase;
    std::string imageBasePath;
    // HTML byte progress, for estimating the section's total page count while it's still building.
    uint32_t bytesConsumed = 0;
    uint32_t totalBytes = 0;
    PageCountEstimate estimate;
    bool stylesIncomplete = false;  // low heap: only some of the CSS rules were loaded
    bool writePosLost = false;      // a card error left the file away from its end: nothing more may be written
    // Held for the whole build, not per tick. Laying out pages is not "idle" just because no
    // button was pressed: the main loop drops the CPU to LOW_POWER_FREQ after
    // IDLE_POWER_SAVING_MS of no input (10 MHz, or 80 with a USB host, against 160 on the C3). A per-tick lock let the
    // throttle re-engage in the gaps between ticks -- measured as six drop/restore cycles inside
    // one 4.6s chapter build, each spending ~62ms at a sixteenth of the clock. Living in
    // BuildContext ties it to exactly the span that must stay at full speed.
    HalPowerManager::Lock powerLock;
  };
  // Opens the committed section file for the read-only probes, quietly when it is absent.
  // See the definition: a missing file is expected there, and the SDK logs unconditionally.
  bool openCommittedFile(HalFile& f) const;
  bool openCommittedFile(HalFile& f, uint8_t& state) const;
  // The same, with where its anchor table is.
  bool openAnchorTable(HalFile& f, uint32_t& offset) const;

  std::unique_ptr<BuildContext> build_;
  bool buildComplete_ = false;
  // Pages laid out by the active build (== build_->lut.size()). Distinct from pageCount,
  // which is the pages *available to read* and also counts a loaded partial file's pages.
  uint16_t builtPageCount_ = 0;
  // A partial section file (suspended build from a previous session) is loaded at filePath.
  // Its pages 0..partialPageCount_-1 are readable while a rebuild extends past them.
  bool partial_ = false;
  uint16_t partialPageCount_ = 0;
  // Parse watermark from the partial's trailer, for estimating the total page count.
  uint32_t partialBytesConsumed_ = 0;
  uint32_t partialTotalBytes_ = 0;
  bool finalizeBuild();
  bool beginBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn);
  // Write the LUTs/anchor map (and, for a partial, the watermark trailer), patch the
  // header, stamp the state byte, and swap the tmp .bin over filePath.
  bool commitBuildFile(uint8_t state, uint32_t bytesConsumed, uint32_t totalBytes);
  // Builds write here and are swapped over filePath only on commit, so a prior
  // partial/finalized file stays readable while a rebuild is in progress.
  std::string binTmpPath() const { return filePath + ".part"; }
  // Read a page already laid out by the in-progress build (page < build LUT size), from
  // the partially-written tmp .bin without disturbing the build's write cursor.
  std::unique_ptr<Page> loadPageDuringBuild(int page, bool* lowMemory);

 public:
  // Constructor and destructor are out-of-line: BuildContext holds a unique_ptr to the
  // forward-declared ChapterHtmlSlimParser, whose full definition is only visible in the .cpp.
  explicit Section(const std::shared_ptr<Epub>& epub, int spineIndex, GfxRenderer& renderer);
  ~Section();
  // retryDegraded: the foreground open may set a chapter saved without all of its styles aside, to lay it out again
  // (see BestEffortMark.h, OldChapterPages.h). Probes and background builds leave it alone.
  bool loadSectionFile(const ReaderRenderSpec& spec, bool retryDegraded = false);
  bool clearCache() const;
  // Pages of an earlier layout wait to be replaced. When the new layout fails, dropping this section puts them back.
  bool hasOldPages() const { return oldPages_.held(); }
  // Reads the section-wide footnote table (v32+): (pageIndex, entry) in document order.
  // Returns false (empty out) for pre-table files or on any read error.
  bool loadSectionFootnotes(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) const override;
  // Read a page straight from the committed file with a LOCAL handle -- no currentPage, no
  // member file handle, and of a build only whether one runs. That is what makes it safe from the render task's
  // background image warm while the loop task owns the build. Returns nullptr if the
  // committed file doesn't have that page yet.
  std::unique_ptr<Page> loadPageAt(int page, bool* lowMemory = nullptr) const;
  bool createSectionFile(const ReaderRenderSpec& spec, const std::function<void()>& popupFn = nullptr);

  // Incremental build: lay out the section a few pages at a time so a large chapter
  // can show its first page immediately and keep the UI responsive while the rest
  // builds. createSectionFile() above is the one-shot wrapper over these.
  //   if (!startBuild(...)) fail;
  //   each tick: buildSomeMore(N); render up to pageCount; when isBuildComplete() stop.
  bool startBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn = nullptr);
  // Lay out up to maxPages more pages (maxPages <= 0 = build to completion). Returns
  // false on error (the build is abandoned). Sets isBuildComplete() when finished.
  // maxMillis (0 = no limit) ends the call once that much wall time has passed, checked between
  // parse steps: background ticks run on the loop task, so a call's cost is how long input waits.
  // yieldNow, when given, is asked after every parse step (4 KB of HTML); true ends the call early
  // so the caller can serve input. Either way the build keeps its state and resumes next call.
  bool buildSomeMore(int maxPages, uint32_t maxMillis = 0, bool (*yieldNow)() = nullptr);
  bool isBuilding() const override { return static_cast<bool>(build_); }
  bool isBuildComplete() const { return buildComplete_; }
  // Best-known total page count: the exact pageCount once finalized, or a smoothed byte-based
  // estimate (pages so far scaled by totalBytes/bytesConsumed, damped by an EMA) while a giant spine
  // is still building, so "page X of Y" / progress don't read off the small build watermark.
  uint16_t estimatedTotalPages() const override;
  // keepPartial: the pages of an earlier build stay readable, for a build that stopped for a reason that
  // may pass, such as low memory.
  void abandonBuild(bool keepPartial);
  // Persist an in-progress build as a partial section file (version sentinel + LUTs +
  // watermark trailer) instead of discarding it, so the next open of this spine can show
  // its pages instantly and only rebuild in the background. Called by the destructor, so
  // any teardown path (exit, sleep, navigation) keeps the work already done. Keeps a
  // pre-existing partial when it covers more pages than this build reached.
  // True when the section still has pages to serve afterwards (the new partial, or an older one
  // it kept); false when the commit failed with nothing older to fall back on.
  bool suspendBuild();
  // True when a partial file was loaded: pageCount is a watermark, not the chapter total.
  bool isPartial() const { return partial_; }
  bool mayHaveMorePages() const override { return isBuilding() || isPartial(); }

  // Unified page read: from the active build if it has reached the page, otherwise from
  // the on-disk file (finalized section, or a partial the rebuild hasn't caught up to).
  // lowMemory is set when the page is null for lack of memory, so the file may be fine.
  std::unique_ptr<Page> loadPage(int page, bool* lowMemory = nullptr);

  std::string getTextFromSectionFile();

  // Resolve an anchor from the in-progress build first, then the on-disk anchor map
  // (covers finalized sections and partials from a previous session).
  std::optional<int> findAnchor(const std::string& anchor) const override;

  // findAnchor() for several ids in one pass over the anchor map: pages[i] is the page of
  // anchors[i], or -1 if it is not reached yet / not in the chapter.
  void findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const override;

  // True if this spine's unzipped HTML is already cached, so a build won't pay the (multi-second on a
  // giant spine) zip inflation. Lets the reader skip the indexing popup on a fast reopen/rebuild.
  bool hasHtmlCache() const;

  // Look up the page number for an anchor id from the section cache file.
  std::optional<int> getPageForAnchor(const std::string& anchor) const;

  // Look up an anchor among the pages built so far by the in-progress build, so an anchor jump
  // (TOC / chapter select, usually the chapter top = page 0) can resolve without laying out the
  // whole chapter. Returns nullopt if the anchor hasn't been reached yet (build more) or no build.
  std::optional<uint16_t> findAnchorDuringBuild(const std::string& anchor) const;

  // Get the page count from the section cache file without fully loading it.
  std::optional<uint16_t> getCachedPageCount() const;

  // Look up the page number for a synthetic paragraph index from XPath p[N].
  std::optional<uint16_t> getPageForParagraphIndex(uint16_t pIndex) const;

  // Look up the page number for a running list-item index from the li LUT.
  std::optional<uint16_t> getPageForListItemIndex(uint16_t liIndex) const;

  // Look up the synthetic paragraph index for the given rendered page.
  std::optional<uint16_t> getParagraphIndexForPage(uint16_t page) const;

  // Exact zero-based visible Unicode-codepoint offset where a rendered page
  // starts. Available from both an active build and finalized/partial caches.
  std::optional<uint32_t> getVisibleTextOffsetForPage(int page) const override;

  // Derive the local page containing an exact visible-text offset. When
  // preferFirstAtOffset is true, ties caused by zero-width content such as an
  // image-only page select the first page at that offset.
  std::optional<int> getPageForVisibleTextOffset(uint32_t offset, bool preferFirstAtOffset = false) const override;

  // True once the active build has laid out a page starting at or past `offset`, i.e.
  // getPageForVisibleTextOffset() can resolve it from the build without laying out more.
  // Lets a caller build to a content target instead of a page number, which is what a
  // re-pagination needs: the old page index no longer names the same content.
  // False with no build running -- there is nothing left to wait for, so the on-disk
  // cache answers directly.
  bool buildReachedVisibleTextOffset(uint32_t offset) const {
    return build_ && !build_->lut.empty() && offset <= build_->lut.back().visibleTextOffset;
  }
};
