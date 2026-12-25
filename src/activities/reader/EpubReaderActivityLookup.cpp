// What EpubReaderActivity does with the text of a page: dictionary lookup, clippings, translation and footnotes.

#include <DictFolder.h>
#include <DictIndex.h>
#include <Epub/Page.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/VerticalSection.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <string>

#include "ClipSelectionActivity.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "DictionaryWordSelectActivity.h"
#include "EpubReaderActivity.h"
#include "EpubReaderClippingListActivity.h"
#include "EpubReaderFootnotesActivity.h"
#include "EpubReaderTranslationActivity.h"
#include "EpubReaderWordLookupActivity.h"
#include "LookupTail.h"
#include "activities/ActivityManager.h"
#include "activities/settings/DictionaryDownloadActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "util/DictionaryInstaller.h"
#include "util/DictionaryRegistry.h"

namespace {
constexpr int CLIP_SELECTION_PAGE_WINDOW = 3;
}  // namespace

void EpubReaderActivity::openDictionaryWordSelect(const bool pageOnScreen, const int lookupAtX, const int lookupAtY,
                                                  const std::string& lookupText) {
  // Japanese always takes the scan-based panel. Chinese does too once its converted dictionary
  // is on the card; without one it still gets the StarDict picker below, character by character.
  if (bookSettings_.isJapanese() || (bookSettings_.isChinese() && DictIndex::isAvailable())) {
    openWordLookupPanel(pageOnScreen, lookupAtX, lookupAtY, lookupText);
    return;
  }
  std::vector<std::string> dictionaryFolders;
  ReaderIdleWork::dictionaryFolders(bookSettings_.language(), dictionaryFolders);
  // The StarDict picker only reads horizontal pages, so in vertical text it counts as no dictionary.
  if (dictionaryFolders.empty() || verticalChapterSeen()) {
    // No usable dictionary for this language: a hold on a word is then a clipping on that word, finger
    // still down so it can be dragged out at once, rather than a message that leads nowhere.
    if (lookupAtX >= 0 && lookupAtY >= 0 && lookupText.empty()) {
      startClipSelection(lookupAtX, lookupAtY, lookupAtX, lookupAtY);
      return;
    }
    offerDictionaryDownload(/*unusableInstalled=*/!dictionaryFolders.empty());
    return;
  }
  // The render task may be laying out this chapter through the file the page is read from, or drop it.
  RenderLock lock(*this);
  if (!section) return;
  const int pageIndex = section->currentPage;
  auto page = section->loadPage(pageIndex);
  if (!page) return;
  auto nextPage = section->loadPageAt(pageIndex + 1);
  lock.unlock();

  // Word geometry must match render(): viewable-area margins plus screen margin.
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += SETTINGS.screenMargin;
  orientedMarginLeft += SETTINGS.screenMargin;

  // The start of the next page, so a sentence the page turn cut off can be finished when the word
  // is saved for sentence mining. Words spaced as prose: this path only serves non-Japanese books.
  std::string nextPageText;
  if (nextPage) {
    nextPageText = lookuptail::spacedWords(*nextPage);
    nextPage.reset();
  }

  // A lookup ends back on the page no matter how it was opened (menu or
  // long-press): the user is mid-reading, not mid-menu.
  auto wordSelect = makeUniqueNoThrow<DictionaryWordSelectActivity>(
      renderer, mappedInput, std::move(page), !useFurigana(), orientedMarginLeft, orientedMarginTop,
      std::move(dictionaryFolders), bookSettings_.language(), effectiveReaderFontId(), lookupAtX, lookupAtY);
  if (!wordSelect) {
    LOG_ERR("ERS", "OOM: word select");
    return;
  }
  wordSelect->setMiningContext(lookupContext(std::move(nextPageText), {}, pageIndex));
  wordSelect->setPageTurnReversed(useReversedPageTurn());
  if (!lookupText.empty()) wordSelect->setLookupText(lookupText);
  startActivityForResult(std::move(wordSelect), [this](const ActivityResult& result) { onLookupPanelResult(result); });
}

void EpubReaderActivity::onLookupPanelResult(const ActivityResult& result) {
  if (lookupPageHeld_) {
    lookupPage_ = VerticalPage();  // move-assigning an empty page frees its buffers
    lookupPageHeld_ = false;
  }
  if (const auto* clip = std::get_if<ClipStartResult>(&result.data); clip && !result.isCancelled) {
    // No section: the lookup dropped a running build; render() rebuilds it and the clip is lost.
    if (!chapterSeen()) {
      requestUpdate();
      return;
    }
    startClipSelection(clip->wordX, clip->wordY, clip->touchX, clip->touchY);
    return;
  }
  requestUpdate();
}

void EpubReaderActivity::startClipSelection(const int initialX, const int initialY, const int dragX, const int dragY) {
  if (verticalChapterSeen()) {
    startVerticalClipSelection(initialX, initialY, dragX, dragY);
    return;
  }
  // As in openDictionaryWordSelect(); held for the few page reads only.
  RenderLock lock(*this);
  if (!section || !epub || section->currentPage < 0 || section->currentPage >= section->pageCount) return;

  const int pageNumber = section->currentPage;
  const uint16_t pageCount = section->pageCount;
  std::vector<std::unique_ptr<Page>> pages;
  pages.reserve(CLIP_SELECTION_PAGE_WINDOW);
  for (int pageOffset = 0; pageOffset < CLIP_SELECTION_PAGE_WINDOW && pageNumber + pageOffset < pageCount;
       ++pageOffset) {
    auto page = section->loadPage(pageNumber + pageOffset);
    if (!page) break;
    if (pageOffset == 0 && initialX >= 0 && dragX < 0 && CLIPPINGS.hasClippings()) {
      const int clippingIndex = clippings_.indexAt(*page, horizontalClippingPage(), initialX, initialY);
      if (clippingIndex >= 0) {
        invalidatePageSnapshot();
        clippings_.removeAt(clippingIndex);
        requestUpdate();
        return;
      }
    }
    pages.push_back(std::move(page));
  }
  lock.unlock();
  if (pages.empty()) {
    LOG_ERR("CLIP", "Failed to load page %d for clipping selection", pageNumber);
    requestUpdate();
    return;
  }

  if (!canAnchorClipping()) return;

  int marginTop, marginLeft;
  clippingMargins(marginTop, marginLeft);

  ClippingSource source = clippingSource(static_cast<uint16_t>(pageNumber), pageCount);

  pageSnapshotArmed_ = true;  // closing the selection redraws this page
  auto activity =
      makeUniqueNoThrow<ClipSelectionActivity>(renderer, mappedInput, std::move(pages), useFurigana(), marginLeft,
                                               marginTop, effectiveReaderFontId(), initialX, initialY);
  if (!activity) {
    LOG_ERR("CLIP", "Failed to allocate clipping selection activity");
    requestUpdate();
    return;
  }
  if (dragX >= 0) activity->continueDragFrom(dragX, dragY);
  startActivityForResult(std::move(activity), [this, source = std::move(source)](const ActivityResult& result) {
    onClipSelectionResult(source, /*vertical=*/false, result);
  });
}

bool EpubReaderActivity::canAnchorClipping() {
  if (buildViewportWidth != 0 && buildViewportHeight != 0) return true;
  LOG_ERR("CLIP", "Cannot anchor clipping before the reader viewport is initialized");
  requestUpdate();
  return false;
}

void EpubReaderActivity::onClipSelectionResult(const ClippingSource& source, const bool vertical,
                                               const ActivityResult& result) {
  // The page goes back to saved clippings only.
  if (vertical) ReaderClippings::setLiveSelection(&clippings_, UINT32_MAX, 0);
  if (result.isCancelled) {
    requestUpdate();
    return;
  }
  const auto& clipping = std::get<ClippingResult>(result.data);
  if (clipping.action == ClippingResult::Action::Unavailable) {
    clippings_.showMessage(StrId::STR_LOW_MEMORY_RETRY);
    requestUpdate();
    return;
  }
  // A vertical selection never leaves its page.
  if (!vertical) {
    RenderLock lock(*this);
    const uint16_t endPage = static_cast<uint16_t>(source.pageNumber + clipping.endPageOffset);
    if (section && currentSpineIndex == source.spineIndex && endPage < section->pageCount) {
      section->currentPage = endPage;
      currentPageVisibleOffset = section->getVisibleTextOffsetForPage(endPage);
    }
  }
  if (clipping.action == ClippingResult::Action::Bookmark) {
    if (addBookmark()) bookmarks_.showMessage();
    requestUpdate();
    return;
  }
  if (clipping.action == ClippingResult::Action::Lookup) {
    // The framebuffer still holds the selection bar and handles; the panel repaints the page under them.
    openDictionaryWordSelect(/*pageOnScreen=*/false, clipping.firstWordX, clipping.firstWordY, clipping.text);
    return;
  }
  if (clipping.action == ClippingResult::Action::Translate) {
    // Repaint the page first so the selection card is gone from the panel's background.
    pendingTranslationText = clipping.text;
    openPanelAfterRender(PanelAfterRender::Translation);
    return;
  }
  uint16_t paragraphIndex = UINT16_MAX;
  if (!vertical) {
    RenderLock lock(*this);
    const uint16_t startPage = static_cast<uint16_t>(source.pageNumber + clipping.startPageOffset);
    if (section) paragraphIndex = section->getParagraphIndexForPage(startPage).value_or(UINT16_MAX);
  }
  invalidatePageSnapshot();
  clippings_.save(source, clipping, paragraphIndex);
  requestUpdate();
}

void EpubReaderActivity::openClippings() {
  if (!CLIPPINGS.hasClippings()) {
    requestUpdate();
    return;
  }
  auto list = makeUniqueNoThrow<EpubReaderClippingListActivity>(renderer, mappedInput);
  if (!list) {
    LOG_ERR("CLIP", "OOM: clipping list");
    return;
  }
  startActivityForResult(std::move(list), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      if (const auto* progress = std::get_if<ProgressChangeResult>(&result.data)) {
        applyProgressChange(*progress);
        return;
      }
    }
    requestUpdate();
  });
}

// A lookup found no dictionary it can use for the book's language. Japanese, Mandarin and Cantonese have a
// download; any language can use a StarDict dictionary copied to its folder on the card.
void EpubReaderActivity::offerDictionaryDownload(const bool unusableInstalled) {
  if (!epub) return;
  static constexpr StrId TITLES[] = {StrId::STR_DICT_STATUS_JA, StrId::STR_DICT_STATUS_ZH, StrId::STR_DICT_STATUS_YUE};
  static_assert(sizeof(TITLES) / sizeof(TITLES[0]) == sizeof(dictinstall::FOLDERS) / sizeof(dictinstall::FOLDERS[0]),
                "one title per download folder");
  const std::string lang = DictionaryRegistry::languageFolder(bookSettings_.language());
  const char* folder = nullptr;
  StrId title = StrId::STR_DICT_NO_DICT_SET;
  for (size_t i = 0; i < sizeof(TITLES) / sizeof(TITLES[0]); ++i) {
    if (lang == dictinstall::FOLDERS[i]) {
      folder = dictinstall::FOLDERS[i];
      title = TITLES[i];
      break;
    }
  }
  char body[200];
  if (lang.empty()) {
    // No language tag: lookup uses the fallback dictionary, not a language folder.
    snprintf(body, sizeof(body), "%s", tr(STR_DICT_MISSING_NO_LANGUAGE));
  } else if (folder && unusableInstalled) {
    snprintf(body, sizeof(body), "%s", tr(STR_DICT_MISSING_VERTICAL));
  } else {
    char dir[48];
    dictLanguageDir(lang.c_str(), dir, sizeof(dir));
    snprintf(body, sizeof(body), folder ? tr(STR_DICT_MISSING_DOWNLOAD_FORMAT) : tr(STR_DICT_MISSING_COPY_FORMAT), dir);
  }
  auto confirmation =
      folder ? makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, I18N.get(title), body, tr(STR_NOT_NOW),
                                                       tr(STR_DOWNLOAD), ConfirmationStyle{.messageBody = true})
             : makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, I18N.get(title), body, tr(STR_OK_BUTTON),
                                                       std::string{},
                                                       ConfirmationStyle{.cancelOnly = true, .messageBody = true});
  if (!confirmation) {
    LOG_ERR("ERS", "OOM: dictionary prompt");
    return;
  }
  startActivityForResult(std::move(confirmation), [this, folder, title](const ActivityResult& result) {
    if (result.isCancelled || !folder || !epub) return;
    // The reader closes, saving its position, and leaving the download screen reopens the book.
    auto download =
        makeUniqueNoThrow<DictionaryDownloadActivity>(renderer, mappedInput, folder, title, epub->getPath());
    if (!download) {
      LOG_ERR("ERS", "OOM: dictionary download");
      return;
    }
    activityManager.replaceActivity(std::move(download));
  });
}

bool EpubReaderActivity::textAtPoint(const int x, const int y, const int reach, bool* const unknown) {
  if (unknown) *unknown = false;
  if (!verticalChapterSeen()) {
    // The lines recorded when the page was drawn, so a tap during its refresh still counts. A
    // fingertip is not a stylus: up to half a line around a line of text is still on it, and the
    // word-select screen then picks the nearest word.
    if (const auto hit = tapText_.hit(x, y, reach)) return *hit;
  }
  int top, left;
  clippingMargins(top, left);
  const int fontId = effectiveReaderFontId();
  // A bounded wait: a page still drawing (the touch already stopped background work) ends within it,
  // so the tap is not misread as empty space; a chapter build can hold the lock for seconds and must
  // not stall input that long. A timeout reports neither text nor space (see `unknown`).
  RenderLock lock{RenderLock::TryFor{1500}};
  if (!lock.held()) {
    if (unknown) *unknown = true;
    return false;
  }
  if (verticalSection) {
    const VerticalPage* vpage = verticalSection->getPage();
    // A chapter still being laid out cannot serve its page here; the lookup panel can (it drops
    // the build and keeps the page), and finds no word if the tap was not on one.
    if (!vpage) return verticalLoad_.loading();
    return textAt(renderer, *vpage, fontId, top, left, x, y, reach);
  }
  if (!section) return false;
  const auto page = section->loadPage(section->currentPage);
  return page && textAt(renderer, *page, fontId, top, left, !useFurigana(), x, y, reach);
}

bool EpubReaderActivity::onClipping(const int x, const int y) {
  if (!chapterSeen() || !CLIPPINGS.hasClippings()) return false;
  // The render task may drop the chapter, and measuring may load glyphs that it reads.
  RenderLock lock(*this);
  if (verticalSection) {
    const VerticalPage* page = verticalSection->getPage();
    return page && clippings_.indexAt(*page, verticalClippingPage(), x, y) >= 0;
  }
  if (!section) return false;
  const auto page = section->loadPage(section->currentPage);
  return page && clippings_.indexAt(*page, horizontalClippingPage(), x, y) >= 0;
}

ClippingSource EpubReaderActivity::clippingSource(const uint16_t pageNumber, const uint16_t pageCount) const {
  std::string chapterTitle;
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex >= 0) chapterTitle = epub->getTocItem(tocIndex).title;
  return {static_cast<uint16_t>(currentSpineIndex),
          pageNumber,
          pageCount,
          readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight)),
          epub->getTitle(),
          epub->getAuthor(),
          std::move(chapterTitle)};
}

void EpubReaderActivity::startVerticalClipSelection(const int initialX, const int initialY, const int dragX,
                                                    const int dragY) {
  if (!verticalChapterSeen() || !epub) return;
  // The page is copied below; a running build could still replace the section underneath.
  if (verticalLoad_.loading()) {
    LOG_ERR("CLIP", "Vertical chapter still building; clipping selection refused");
    requestUpdate();
    return;
  }
  // Everything that reads the section's page slot happens under the render lock: the render
  // task's warm tail re-faults that slot for the next page, which is why the activity gets a COPY
  // of the page. startActivityForResult() only queues, so it is called after the lock is released.
  std::unique_ptr<ClipSelectionActivity> activity;
  uint16_t pageNumber = 0;
  uint16_t pageCount = 0;
  {
    RenderLock lock(*this);
    const VerticalPage* vpage = verticalSection ? verticalSection->getPage() : nullptr;
    if (!vpage || vpage->isImagePage()) {
      requestUpdate();
      return;
    }
    if (initialX >= 0 && dragX < 0 && CLIPPINGS.hasClippings()) {
      const int clippingIndex = clippings_.indexAt(*vpage, verticalClippingPage(), initialX, initialY);
      if (clippingIndex >= 0) {
        invalidatePageSnapshot();
        clippings_.removeAt(clippingIndex);
        requestUpdate();
        return;
      }
    }
    // The copy is the page's glyph vector plus its text pool; refuse rather than abort on a heap
    // that cannot hold it (vector copies are not nothrow).
    // Three blocks go on the heap for a selection: this page copy, the activity's cell boxes and
    // its text pool. Font caches are what splits the heap after a long session (device: 58 KB
    // free, 20 KB largest block, and the boxes still failed); the activity prewarms the page's
    // glyphs again anyway, so dropping them first costs nothing.
    glyphWarm_.releaseAll();
    LOG_DBG("CLIP", "Vertical selection: maxAlloc after reclaim = %u", ESP.getMaxAllocHeap());
    const size_t copyBytes = vpage->glyphs.size() * sizeof(VerticalGlyph) + 4 * 1024;
    const size_t cellBytes = ClipSelectionActivity::verticalCellBytes();
    if (ESP.getMaxAllocHeap() < std::max(copyBytes, cellBytes) + 4 * 1024 ||
        ESP.getFreeHeap() < copyBytes + cellBytes + 8 * 1024) {
      LOG_ERR("CLIP", "Not enough heap to copy the vertical page (%u bytes)", static_cast<unsigned>(copyBytes));
      clippings_.showMessage(StrId::STR_LOW_MEMORY_RETRY);
      requestUpdate();
      return;
    }
    pageNumber = static_cast<uint16_t>(verticalSection->currentPage);
    pageCount = verticalSection->pageCount;
    pageSnapshotArmed_ = true;  // the selection repaints this page, and so does its close
    int marginTop, marginLeft;
    clippingMargins(marginTop, marginLeft);
    activity =
        makeUniqueNoThrow<ClipSelectionActivity>(renderer, mappedInput, VerticalPage(*vpage), useFurigana(), marginLeft,
                                                 marginTop, effectiveReaderFontId(), initialX, initialY);
  }
  if (!activity) {
    LOG_ERR("CLIP", "OOM: vertical clipping selection");
    clippings_.showMessage(StrId::STR_LOW_MEMORY_RETRY);
    requestUpdate();
    return;
  }
  activity->setRepaintPage(this, &repaintPageForPanelThunk);
  activity->setLiveSelection(&clippings_, &ReaderClippings::setLiveSelection);
  activity->setCellPx(verticalCellPx(renderer, effectiveReaderFontId()));
  if (dragX >= 0) activity->continueDragFrom(dragX, dragY);
  if (!canAnchorClipping()) return;
  ClippingSource source = clippingSource(pageNumber, pageCount);

  startActivityForResult(std::move(activity), [this, source = std::move(source)](const ActivityResult& result) {
    onClipSelectionResult(source, /*vertical=*/true, result);
  });
}

bool EpubReaderActivity::fillLookupScan(void* ctx, const int page, WordSelectionScan& scan) {
  auto* self = static_cast<EpubReaderActivity*>(ctx);
  // Built exactly as the panel builds its scan, or the cache would not match it.
  std::string tail;
  uint32_t tailParagraph = 0;
  if (self->verticalSection) {
    const VerticalPage* vpage = self->verticalSection->getPage();
    if (!vpage || vpage->isImagePage()) return false;
    tailParagraph = self->verticalLookupTail(tail, nullptr);
    vpage = self->verticalSection->getPage();  // the tail's getPage() may have re-faulted the slot
    if (!vpage) return false;
    scan.initFromVerticalPage(*vpage, verticalCellPx(self->renderer, self->effectiveReaderFontId()));
  } else {
    const auto hpage = self->section->loadPage(page);
    if (!hpage) return false;
    std::string miningTail;
    self->horizontalLookupTail(page, tail, miningTail);
    // The panel adds line geometry; the cache keys on the text alone, so it matches without it.
    scan.initFromPage(*hpage, nullptr);
  }
  if (!tail.empty()) scan.appendLookupContext(tail, tailParagraph);
  return true;
}

void EpubReaderActivity::horizontalLookupTail(const int pageIndex, std::string& lookupTail, std::string& miningTail) {
  lookuptail::reserve(lookupTail, &miningTail);
  std::unique_ptr<Page> nextPage;
  {
    RenderLock lock(*this);
    if (section) nextPage = section->loadPageAt(pageIndex + 1);
  }
  if (nextPage) lookuptail::append(*nextPage, lookupTail, miningTail);
}

uint32_t EpubReaderActivity::verticalLookupTail(std::string& lookupTail, std::string* miningTail) {
  lookuptail::reserve(lookupTail, miningTail);
  const VerticalPage* nextPage = verticalSection->getPage(verticalSection->currentPage + 1);
  return nextPage ? lookuptail::append(*nextPage, lookupTail, miningTail) : 0;
}

void EpubReaderActivity::openWordLookupPanel(const bool pageOnScreen, const int lookupAtX, const int lookupAtY,
                                             const std::string& selectionText) {
  idleWork_.dropLookupScan();  // the panel scans (or loads the cache) itself; give it the heap
  requestVerticalBuildNotice();
  if (!epub) return;
  if (!DictIndex::isAvailable()) {
    // As for the StarDict path: without a dictionary a hold on a word starts a clipping on it.
    if (lookupAtX >= 0 && lookupAtY >= 0 && selectionText.empty()) {
      startClipSelection(lookupAtX, lookupAtY, lookupAtX, lookupAtY);
      return;
    }
    LOG_ERR("ERS", "Word lookup: no dictionary (%s / %s)", DictIndex::vocabIdxPath(), DictIndex::vocabDatPath());
    offerDictionaryDownload();
    return;
  }
  // The scan-result cache path lets a re-open of the same page skip the dictionary scan.
  const std::string scanCachePath = epub->getCachePath() + "/wlscan.bin";
  if (verticalChapterSeen()) {
    // Page geometry for the panel's word cursor, captured BEFORE the font release below:
    // verticalCellPx probes the reference glyph out of the reader font, and a released SD font
    // answers with the line height instead -- a cell that disagrees with the pixels on screen.
    WordSelectContext selectCtx;
    int viewableRight = 0;
    int viewableBottom = 0;
    renderer.getOrientedViewableTRBL(&selectCtx.marginTop, &viewableRight, &viewableBottom, &selectCtx.marginLeft);
    selectCtx.marginTop += SETTINGS.screenMargin;
    selectCtx.marginLeft += SETTINGS.screenMargin;
    selectCtx.repaintPage = &EpubReaderActivity::repaintPageForPanelThunk;
    selectCtx.repaintCtx = this;
    // Where the finger was, when a long press opened this. The panel replays it as a tap on
    // that word; -1 (the menu and key paths) leaves it to place its own cursor.
    selectCtx.lookupAtX = lookupAtX;
    selectCtx.lookupAtY = lookupAtY;
    // Only a touch selection can span several words.
    if (mappedInput.hasTouch()) selectCtx.selectionText = selectionText;
    // Only when the framebuffer really holds what the panel shows. It does not after a chapter
    // build: the early render put the page on the e-ink, then the build borrowed the buffer's
    // bytes as inflate scratch. Skipping the repaint there composites the cursor onto whatever
    // the inflate left and flushes a blank page.
    // Built under the render lock, started after it: the constructor's scan copies every glyph
    // out of *page, and the pointer is only valid while nothing else re-faults the section's
    // single page slot -- which the render task's warm tail does, for seconds at a time. This
    // exact race is what corrupted the glyph vector before the reported heap_caps_free panic
    // (see currentPageText()). startActivityForResult() only queues, so it must not be called
    // with the lock held (ActivityManager takes it again to perform the push).
    // Same reclaim as the horizontal branch below, for the same reason: the scan aborts on a
    // failed allocation (pushGlyphSafe -> scanTruncated) and shows whatever it had, which
    // surfaces as INCOMPLETE matches rather than none. A running vertical build is dropped below;
    // the glyph caches are the bulk of what is left and reload lazily on the next page.
    std::unique_ptr<Activity> panel;
    {
      RenderLock lock(*this);
      if (!verticalSection) return;  // dropped while this waited
      selectCtx.cellPx = verticalCellPx(renderer, effectiveReaderFontId());
      selectCtx.pageOnScreen = pageOnScreen && !renderer.frameBufferContentsStale();
      pageSnapshotArmed_ = true;  // the panel repaints this page, and so does its close
      glyphWarm_.releaseAll();
      LOG_DBG("ERS", "Word lookup (vertical): maxAlloc after reclaim = %u", ESP.getMaxAllocHeap());
      // Start of the NEXT page, so a word split across the boundary can still be looked up
      // (#201). Fetched BEFORE the current page and copied into a string: getPage() hands out a
      // pointer into the section's page cache, so asking for another page can invalidate the one
      // already held.
      std::string lookupTail;
      // The same walk, carried further, finishes a sentence the page turn cut off when the word
      // is saved for sentence mining. Kept apart from lookupTail, which becomes scan glyphs.
      std::string miningTail;
      const uint32_t lookupTailParagraph = verticalLookupTail(lookupTail, &miningTail);
      const int pageIndex = verticalSection->currentPage;
      const VerticalPage* page = nullptr;
      // A chapter still building holds most of the heap, and it stays held while the panel is in
      // front because the build only advances in this activity's loop. Drop the build, keep the
      // page; render() lays the chapter out again, in the background, at this page once the panel
      // closes.
      if (verticalLoad_.loading() && verticalSection->isBuilding()) {
        savePageOfUnfinishedLoad();  // the reader can go Home or sleep from the panel
        lookupSpan_ = sectionPageSpan();
        lookupPageHeld_ = verticalSection->abandonBuildKeepingPage(pageIndex, lookupPage_);
        if (lookupPageHeld_) {
          page = &lookupPage_;
        } else {
          lookupPage_ = VerticalPage();  // a failed read can leave a partial page behind
          LOG_ERR("ERS", "Word lookup: page %d not readable after dropping the build", pageIndex);
        }
        // The preview's page number is a guess; its text position is exact.
        if (showsAnchorPreview() || !keepTextForOldPages(pageIndex)) {
          placeToOpen.settleOn(pageIndex, /*keepText=*/showsAnchorPreview());
        }
        dropVerticalSection();
        glyphWarm_.releaseAll();
        LOG_INF("ERS", "Word lookup: dropped the vertical build at page %d (maxAlloc=%u)", pageIndex,
                ESP.getMaxAllocHeap());
      } else {
        page = verticalSection->getPage();
      }
      if (page) {
        auto lookup = makeUniqueNoThrow<EpubReaderWordLookupActivity>(
            renderer, mappedInput, *page, scanCachePath, static_cast<uint16_t>(currentSpineIndex),
            static_cast<uint16_t>(pageIndex), selectCtx, lookupTail, lookupTailParagraph);
        if (!lookup) {
          LOG_ERR("ERS", "OOM: word lookup panel");
        } else {
          lookup->setMiningContext(lookupContext(std::move(miningTail), bookSettings_.language(), pageIndex));
          lookup->setPageTurnReversed(useReversedPageTurn());
          panel = std::move(lookup);
        }
      }
    }
    if (panel) {
      startActivityForResult(std::move(panel), [this](const ActivityResult& result) { onLookupPanelResult(result); });
    } else {
      if (lookupPageHeld_) {
        lookupPage_ = VerticalPage();
        lookupPageHeld_ = false;
      }
      requestUpdate();  // a dropped build restarts from render()
    }
  } else if (chapterSeen()) {
    // loadPage(), not loadPageAt(): with the incremental build the current page often lives only
    // in the in-progress .part file, and loadPageAt() reads the COMMITTED file -- it returned
    // nullptr and Word Lookup silently did nothing in horizontal mode while vertical (which has
    // no incremental build) worked. loadPage() serves from the active build first.
    std::unique_ptr<Page> page;
    // Read before the suspend: a failed one drops `section` (the page itself is already owned here).
    int pageIndex = 0;
    // The same word cursor as the vertical page above, on a page set in lines.
    WordSelectContext selectCtx;
    selectCtx.lines = true;
    selectCtx.repaintPage = &EpubReaderActivity::repaintPageForPanelThunk;
    selectCtx.repaintCtx = this;
    selectCtx.lookupAtX = lookupAtX;
    selectCtx.lookupAtY = lookupAtY;
    // Only a touch selection can span several words.
    if (mappedInput.hasTouch()) selectCtx.selectionText = selectionText;
    WordSelectionScan::LineGeometry geometry;
    {
      RenderLock lock(*this);
      if (!section) return;  // dropped while this waited
      pageIndex = section->currentPage;
      selectCtx.marginLeft = pageLinks_.marginLeft();
      selectCtx.marginTop = pageLinks_.marginTop();
      const int fontId = effectiveReaderFontId();
      selectCtx.cellPx = renderer.getLineHeight(fontId);
      selectCtx.pageOnScreen = pageOnScreen && !renderer.frameBufferContentsStale();
      pageSnapshotArmed_ = true;  // the panel repaints this page, and so does its close
      page = section->loadPage(pageIndex);
      // Before the font release below, like the vertical cell: the page was just drawn, so every
      // advance is still in RAM.
      if (page) WordSelectionScan::measurePage(*page, renderer, fontId, !useFurigana(), geometry);
      if (page && section->isBuilding()) suspendSectionBuild();
      if (page) {
        glyphWarm_.releaseAll();
      }
    }
    if (page) {
      // Hand the dictionary a heap it can work in. An incremental build keeps its parser,
      // BuildContext and page LUT resident for as long as the chapter is open -- the one-shot
      // build this replaced freed all of it when it finished -- and the panel arrived with a
      // ~6KB largest block, at which DictIndex refuses EVERY entry it finds ("Skipping entry
      // (43 bytes, maxAlloc=6132)"). Matches were found and could not be loaded, which the UI
      // reported as "no match found". Vertical mode has no incremental build, hence no symptom.
      //
      // Suspend rather than abandon: suspendBuild() persists what was laid out as a partial
      // section file, so the pages already built stay readable and the rebuild resumes from
      // that watermark instead of starting over. The page above is already loaded, so nothing
      // here needs the build to still be live.
      LOG_DBG("ERS", "Word lookup: maxAlloc after reclaim = %u", ESP.getMaxAllocHeap());

      std::string lookupTail;
      std::string miningTail;
      horizontalLookupTail(pageIndex, lookupTail, miningTail);

      auto lookup = makeUniqueNoThrow<EpubReaderWordLookupActivity>(
          renderer, mappedInput, *page, scanCachePath, static_cast<uint16_t>(currentSpineIndex),
          static_cast<uint16_t>(pageIndex), lookupTail, geometry.valid() ? selectCtx : WordSelectContext{}, &geometry);
      if (!lookup) {
        LOG_ERR("ERS", "OOM: word lookup panel");
        requestUpdate();  // the build was suspended for the panel; the next render resumes it
        return;
      }
      lookup->setMiningContext(lookupContext(std::move(miningTail), bookSettings_.language(), pageIndex));
      lookup->setPageTurnReversed(useReversedPageTurn());
      startActivityForResult(std::move(lookup), [this](const ActivityResult& result) { onLookupPanelResult(result); });
    }
  }
}

bool EpubReaderActivity::refreshSectionFootnotesIfBuilt() {
  // The render task loads, builds and drops the chapter, and fills the lists.
  RenderLock lock;
  // Nothing to re-read while the build is still running (the table is written last). An empty list
  // on a finished section is also the normal "chapter has no notes" case -- the retry costs one
  // small read on menu/panel open.
  if (pageLinks_.chapterNoteCount() == 0) {
    const PagedChapter* const open = chapter();
    const bool building = verticalSection ? verticalLoad_.loading() : open && open->isBuilding();
    if (open && !building) pageLinks_.loadChapterNotes(*open);
  }
  return pageLinks_.hasNotes();
}

void EpubReaderActivity::openPanelAfterRender(const PanelAfterRender panel) {
  panelPageReady.store(false, std::memory_order_relaxed);
  panelAfterRender.store(panel, std::memory_order_relaxed);
  requestUpdate();
}

void EpubReaderActivity::openTranslationPanel() {
  if (!pendingTranslationText.empty()) {
    std::string text = std::move(pendingTranslationText);
    pendingTranslationText.clear();
    openTranslationFor(std::move(text), StrId::STR_TRANSLATE);
    return;
  }
  std::string pageText = currentPageText();
  if (!pageText.empty()) openTranslationFor(std::move(pageText), StrId::STR_TRANSLATE_PAGE);
}

std::string EpubReaderActivity::currentPageText() {
  // The render task can drop the chapter, and it loads pages into the one page slot of a vertical chapter: the lock
  // spans every use of that page.
  RenderLock lock(*this);
  if (verticalSection) {
    const VerticalPage* page = verticalSection->getPage();
    return page ? PageTextExtractor::fromVerticalPage(*page) : std::string();
  }
  return section ? section->getTextFromSectionFile() : std::string();
}

void EpubReaderActivity::openTranslationFor(std::string text, const StrId title) {
  // The extracted text is all Translation needs -- the Section/VerticalSection object
  // itself (current page's resident glyphs, page index) is dead weight for the duration of
  // the activity, and Translation's TLS handshake needs every contiguous byte it can get
  // (see MIN_HEAP_FOR_TLS in EpubReaderTranslationActivity.cpp).
  {
    RenderLock lock(*this);  // the render task may still be in its warm tail
    dropSectionsKeepingPosition();
    glyphWarm_.releaseAll();
  }
  auto translation =
      makeUniqueNoThrow<EpubReaderTranslationActivity>(renderer, mappedInput, std::move(text), "", false, title);
  if (!translation) return showLowMemory();
  translation->setPageTurnReversed(useReversedPageTurn());
  startActivityForResult(std::move(translation), [this](const ActivityResult&) { requestUpdate(); });
}

// The long-press shortcut's entry point. This reader shows footnotes as the panel the menu opens,
// over the page that is already on screen, so there is no menu to return to on cancel.
void EpubReaderActivity::openFootnoteSelect(const bool /*reopenMenuOnCancel*/) { openFootnotesPanel(); }

void EpubReaderActivity::toggleFootnotes() {
  if (places_.hasLink()) {
    restoreSavedPosition();
  } else {
    openFootnotesPanel();
  }
}

bool EpubReaderActivity::openFootnotesPanel(const char* href) {
  // The render task replaces the chapter and the page's footnotes.
  RenderLock lock;
  refreshSectionFootnotesIfBuilt();
  // Prefer the chapter-wide list (section file v32+); fall back to the current page's own
  // footnotes for sections built by older firmware. The panel opens at the footnote nearest
  // the current page: the first one ON the page, else the most recently passed one.
  const int startIndex = pageLinks_.buildPanelList(shownPage(0), href);
  if (startIndex < 0) return false;
  lock.unlock();

  auto footnotes = makeUniqueNoThrow<EpubReaderFootnotesActivity>(renderer, mappedInput, pageLinks_.panelList(),
                                                                  epub.get(), currentSpineIndex, startIndex);
  if (!footnotes) {
    if (!href) showLowMemory();
    return false;
  }
  footnotes->setPageTurnReversed(useReversedPageTurn());
  startActivityForResult(std::move(footnotes), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      const auto& footnoteResult = std::get<FootnoteResult>(result.data);
      navigateToHref(footnoteResult.href, true);
    }
    requestUpdate();
  });
  return true;
}

sentencemining::BookContext EpubReaderActivity::lookupContext(std::string nextPageText, std::string language,
                                                              const int pageIndex) {
  sentencemining::BookContext context{getBookTitle(), getBookAuthor(), std::move(nextPageText), std::move(language),
                                      bookPath};
  if (!SETTINGS.vocabularyHistoryEnabled || !epub) return context;
  // A chapter is a spine item here: the word's own TOC entry would need its offset on the page.
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex != -1) context.chapter = epub->getTocItem(tocIndex).title;
  context.page = static_cast<uint16_t>(pageIndex + 1);
  context.spine = static_cast<uint16_t>(currentSpineIndex);
  if (vocabularyMetadataBook != epub.get()) {
    vocabularyMetadataBook = epub.get();
    vocabularyMetadata = makeUniqueNoThrow<Epub::SyncMetadata>();
    if (vocabularyMetadata && !epub->loadSyncMetadata(*vocabularyMetadata)) vocabularyMetadata.reset();
  }
  if (vocabularyMetadata) {
    context.series = vocabularyMetadata->series;
    context.seriesIndex = vocabularyMetadata->seriesIndex;
  }
  return context;
}
