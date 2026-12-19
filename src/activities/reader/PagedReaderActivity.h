#pragma once

#include <MangaPanel.h>

#include <string>
#include <utility>
#include <vector>

#include "../../BookmarkEntry.h"
#include "EpubReaderMenuActivity.h"
#include "ReaderActivity.h"

struct PagedSyncBook;

// Readers whose position is one page index (XTC, manga). Owns that index and the pieces that
// only need it: bookmarks, the synced position, sync, percent jumps and the screenshot info.
class PagedReaderActivity : public ReaderActivity {
 protected:
  using ReaderActivity::ReaderActivity;

  uint32_t currentPage = 0;  // 0-based; pageCount() while the end-of-book screen shows

  std::vector<BookmarkEntry> cachedBookmarks;
  bool currentPageBookmarked = false;
  bool showBookmarkMessage = false;
  bool bookmarkRemoved = false;  // the last toggle removed a bookmark (popup text)
  unsigned long bookmarkMessageTime = 0UL;
  bool pendingScreenshot = false;
  // Swallows the Confirm release that opened the book, so it doesn't open the reader menu.
  bool ignoreNextConfirmRelease = false;

  virtual uint32_t pageCount() const = 0;
  // File or folder that bookmarks, the synced position and the saved page are keyed by.
  virtual std::string positionKey() const = 0;
  virtual void saveProgress() const = 0;
  virtual void loadProgress() = 0;
  // Moves to a page known to be in range; readers with per-page state reset it here.
  virtual void goToPage(uint32_t page) { currentPage = page; }
  virtual std::string bookmarkSummary() const;
  // The book's chapters with their first pages, in page order; empty when it has none.
  virtual std::vector<manga::TocEntry> chapters() const { return {}; }
  // Metadata beyond page, count, title and author.
  virtual void fillSyncBook(PagedSyncBook&) const {}

  void loadCachedBookmarks();
  void updateBookmarkFlag();
  // Bookmarks the page, or removes its bookmark, and shows the popup.
  void toggleBookmark();
  // Hides the bookmark popup once it has been up long enough. True when it was hidden.
  bool expireBookmarkMessage();
  // Handles the menu actions every paged reader shares. False for the others.
  bool handlePagedMenuAction(EpubReaderMenuActivity::MenuAction action);
  virtual void launchMenu() = 0;
  // Confirm: a hold starts a sync, a release (or the touch menu gesture) opens the reader menu.
  // True when it handled the input.
  bool handleMenuInput(bool touchMenu);
  void launchPercentJump();
  bool launchSync(bool withClockAndInsights);

  void jumpToPercent(int percent) override;
  bool writeSyncedPosition() override;
  int syncedPositionPercent() override;
  bool startShortcutSync() override;
  bool startProgressSync() override { return launchSync(false); }
  bool isAtEndOfBook() const override { return hasBook() && currentPage >= pageCount(); }
  // One turn, as the page keys do it; false when there was nowhere to go.
  bool pageTurn(bool forward) override;
  // Moves SKIP_PAGE_COUNT pages; only the sign of amount counts.
  bool skipPages(int amount) override;
  // The Reader Menu, Create Clipping, Bookmark, Links and footnotes and Dictionary actions do nothing
  // in these books (remote Confirm still opens the menu). A new shortcut needs its own answer here.
  static_assert(kLastRemoteShortcut == RemoteShortcut::Dictionary);
  bool supportsRemoteShortcuts() const override { return false; }
  bool remoteShortcut(RemoteShortcut /*shortcut*/) override { return false; }
  // The turn itself, for readers that step through more than pages.
  virtual bool stepPage(bool forward);

  static constexpr uint32_t SKIP_PAGE_COUNT = 10;

 public:
  ScreenshotInfo getScreenshotInfo() const override;
};
