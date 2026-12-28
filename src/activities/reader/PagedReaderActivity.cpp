#include "PagedReaderActivity.h"

#include <Arduino.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>

#include "ChapterListActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "HapticFeedback.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncActivity.h"
#include "MangaBookmarksActivity.h"
#include "ReaderUtils.h"
#include "activities/ActivityManager.h"
#include "util/BookProgress.h"
#include "util/ProgressFile.h"
#include "util/SyncedPosition.h"

// Page bookmarks reuse BookmarkEntry: spine index 0, chapter page count = book page count,
// chapter progress = the bookmarked page.
namespace {
struct BookPage {
  uint32_t pageCount;
  uint32_t page;
};

bool isPageBookmark(const void* ctx, const BookmarkEntry& b) {
  const auto* at = static_cast<const BookPage*>(ctx);
  return b.computedSpineIndex == 0 && b.computedChapterPageCount == at->pageCount &&
         b.computedChapterProgress == at->page;
}
}  // namespace

std::string PagedReaderActivity::bookmarkSummary() const {
  char buf[32];
  snprintf(buf, sizeof(buf), tr(STR_PAGE_NUMBER_FORMAT), currentPage + 1);
  return buf;
}

void PagedReaderActivity::loadCachedBookmarks() {
  if (hasBook()) {
    bookmarks.load(positionKey());
  } else {
    bookmarks.clear();
  }
}

void PagedReaderActivity::toggleBookmark() {
  if (!hasBook()) return;
  const uint32_t count = pageCount();
  if (count == 0) return;
  // These readers show no mark on the page: the toggle follows the file.
  if (!bookmarks.readyToChange(positionKey(), nullptr)) {
    bookmarks.showMessage();
    return;
  }

  const BookPage at{count, currentPage};
  if (!bookmarks.removeMatching({&at, &isPageBookmark})) {
    BookmarkEntry entry;
    entry.percentage = static_cast<float>(currentPage) / static_cast<float>(count);
    entry.summary = bookmarkSummary();
    entry.computedSpineIndex = 0;
    entry.computedChapterPageCount = static_cast<uint16_t>(std::min<uint32_t>(count, 0xFFFF));
    entry.computedChapterProgress = static_cast<uint16_t>(std::min<uint32_t>(currentPage, 0xFFFF));
    bookmarks.add(entry);
  }

  if (!bookmarks.save(positionKey(), {&at, &isPageBookmark})) {
    LOG_ERR("PRA", "Failed to save bookmarks for: %s", positionKey().c_str());
  }
  bookmarks.showMessage();
}

bool PagedReaderActivity::pageTurn(const bool forward) {
  if (!hasBook()) return false;
  if (isAtEndOfBook()) {
    if (forward) return false;
    onReturnFromEndOfBook();
    requestUpdate();
    return true;
  }
  return stepPage(forward);
}

bool PagedReaderActivity::stepPage(const bool forward) {
  if (!forward && currentPage == 0) return false;
  currentPage += forward ? 1 : -1;
  if (forward && endOfBookTakenOver()) return false;
  requestUpdate();
  return true;
}

bool PagedReaderActivity::skipPages(const int amount) {
  if (!hasBook()) return false;
  if (isAtEndOfBook()) return pageTurn(amount > 0);
  const uint32_t before = currentPage;
  const uint32_t count = pageCount();
  // Past the last page: the end-of-book screen, as a single turn from the last page.
  const uint32_t target =
      amount > 0 ? std::min(before + SKIP_PAGE_COUNT, count) : before - std::min(before, SKIP_PAGE_COUNT);
  if (target >= count) stopAutoPageTurn();
  goToPage(target);
  if (target >= count && endOfBookTakenOver(0)) return false;
  requestUpdate();
  return target != before;
}

void PagedReaderActivity::jumpToPercent(const int percent) {
  const uint32_t count = hasBook() ? pageCount() : 0;
  if (count == 0) return;
  goToPage(std::min<uint32_t>(static_cast<uint32_t>(std::max(percent, 0)) * count / 100, count - 1));
  requestUpdate();
}

void PagedReaderActivity::launchPercentJump() {
  const uint32_t count = hasBook() ? pageCount() : 0;
  if (count == 0) return;
  const int initialPercent = static_cast<int>((currentPage + 1) * 100 / count);
  startActivityForResult(makeUniqueNoThrow<EpubReaderPercentSelectionActivity>(renderer, mappedInput, initialPercent,
                                                                               /*scrubOnEnter=*/true),
                         [this, initialPercent](const ActivityResult& result) {
                           // The picker opens at the end of the visible page, which maps to the next page.
                           const int percent =
                               result.isCancelled ? initialPercent : std::get<PercentResult>(result.data).percent;
                           if (percent != initialPercent) jumpToPercent(percent);
                           requestUpdate();
                         });
}

bool PagedReaderActivity::handlePagedMenuAction(const EpubReaderMenuActivity::MenuAction action) {
  using MenuAction = EpubReaderMenuActivity::MenuAction;
  switch (action) {
    case MenuAction::SELECT_CHAPTER: {
      auto list = hasBook() ? chapters() : std::vector<manga::TocEntry>{};
      // Without chapters the item jumps by percent instead.
      if (list.empty()) {
        launchPercentJump();
        return true;
      }
      auto source = makeUniqueNoThrow<PageChapterSource>(std::move(list), currentPage);
      startActivityForResult(
          source ? makeUniqueNoThrow<ChapterListActivity>(renderer, mappedInput, std::move(source)) : nullptr,
          [this](const ActivityResult& result) {
            if (!result.isCancelled && hasBook()) {
              const uint32_t target = std::get<PageResult>(result.data).page;
              if (target < pageCount()) goToPage(target);
            }
            requestUpdate();
          });
      return true;
    }
    case MenuAction::GO_TO_PERCENT:
      launchPercentJump();
      return true;
    case MenuAction::TOGGLE_BOOKMARK:
      toggleBookmark();
      requestUpdate();
      return true;
    case MenuAction::BOOKMARKS:
      if (!hasBook()) return true;
      startActivityForResult(
          makeUniqueNoThrow<MangaBookmarksActivity>(renderer, mappedInput, positionKey(), chapters()),
          [this](const ActivityResult& result) {
            if (!result.isCancelled && hasBook()) {
              const uint32_t target = std::get<PageResult>(result.data).page;
              if (target < pageCount()) goToPage(target);
            }
            requestUpdate();
          });
      return true;
    case MenuAction::SCREENSHOT:
      pendingScreenshot = true;
      requestUpdate();
      return true;
    case MenuAction::SYNC:
      launchSync(false);
      return true;
    default:
      return false;
  }
}

#if FREEINK_CAP_TOUCH
bool PagedReaderActivity::onTapZoneAction(const tap_zones::Action action) {
  using MenuAction = EpubReaderMenuActivity::MenuAction;
  switch (action) {
    case tap_zones::Action::Bookmarks:
      return handlePagedMenuAction(MenuAction::BOOKMARKS);
    case tap_zones::Action::ToggleBookmark:
      return handlePagedMenuAction(MenuAction::TOGGLE_BOOKMARK);
    default:
      // Text Settings has nothing to change here: the pages are pictures.
      return ReaderActivity::onTapZoneAction(action);
  }
}
#endif

bool PagedReaderActivity::handleMenuInput(const bool touchMenu) {
  if (!ignoreNextConfirmRelease && ReaderUtils::confirmHoldStartsSync(mappedInput)) {
    launchSync(false);
    return true;
  }
  if (!mappedInput.wasReleased(MappedInputManager::Button::Confirm) && !touchMenu) return false;
  if (ignoreNextConfirmRelease) {
    ignoreNextConfirmRelease = false;
  } else {
    if (touchMenu) haptic_feedback::touchAction();
    launchMenu();
  }
  return true;
}

ScreenshotInfo PagedReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Xtc;
  const uint32_t count = hasBook() ? pageCount() : 0;
  // The end-of-book screen sits at currentPage == count; report the last page.
  const uint32_t page = count > 0 ? std::min(currentPage, count - 1) : currentPage;
  if (hasBook()) {
    snprintf(info.title, sizeof(info.title), "%s", getBookTitle().c_str());
    info.totalPages = static_cast<int>(count);
    info.progressPercent = count > 0 ? static_cast<int>((page + 1) * 100 / count) : 0;
    // The percent already counts the visible page as read.
    info.endProgressPercent = info.progressPercent;
  }
  info.currentPage = static_cast<int>(page) + 1;
  return info;
}

bool PagedReaderActivity::mustKeepSavedPage(const std::string& cachePath) const {
  if (progressKnown || currentPage != 0 || !ProgressFile::exists(cachePath)) return false;
  LOG_ERR("READER", "Saved page could not be read; keeping it");
  return true;
}

bool PagedReaderActivity::writeSyncedPosition() {
  syncedPosition::Position position;
  if (syncedPositionPercent() < 0 || !syncedPosition::load(positionKey(), position)) return false;
  if (!writePageProgress(positionKey(), syncedPosition::pageOf(position, pageCount()))) return false;
  syncedPosition::dismiss(positionKey());
  // The page in memory too: leaving the reader saves it over the record otherwise.
  RenderLock lock(*this);
  loadProgress();
  return true;
}

int PagedReaderActivity::syncedPositionPercent() {
  syncedPosition::Position position;
  const uint32_t count = hasBook() ? pageCount() : 0;
  if (count == 0 || !syncedPosition::load(positionKey(), position)) return -1;
  const uint32_t targetPage = syncedPosition::pageOf(position, count);
  // Read past it here since it was fetched: going there would be going back. Pages, not the rounded
  // percentages, which put neighbouring pages of a long book on the same whole number.
  uint32_t ownPage = 0;
  if (!readPageProgress(positionKey(), ownPage)) {
    // A saved page that could not be read may be further on.
    if (ProgressFile::exists(bookCachePath(positionKey()))) return -1;
  } else if (targetPage <= ownPage) {
    syncedPosition::dismiss(positionKey());
    return -1;
  }
  return static_cast<int>(targetPage * 100 / count);
}

bool PagedReaderActivity::startShortcutSync() { return KOREADER_STORE.hasCredentials() && launchSync(true); }

bool PagedReaderActivity::launchSync(const bool withClockAndInsights) {
  if (!hasBook()) return false;
  saveProgress();
  PagedSyncBook paged;
  paged.page = currentPage;
  paged.pageCount = pageCount();
  paged.title = getBookTitle();
  paged.author = getBookAuthor();
  fillSyncBook(paged);
  auto sync = makeUniqueNoThrow<KOReaderSyncActivity>(renderer, mappedInput, positionKey(), std::move(paged));
  if (!sync) {
    LOG_ERR("SYNC", "OOM: sync activity");
    return false;
  }
  if (withClockAndInsights) sync->alsoSyncClockAndInsights();
  activityManager.replaceActivity(std::move(sync));
  return true;
}
