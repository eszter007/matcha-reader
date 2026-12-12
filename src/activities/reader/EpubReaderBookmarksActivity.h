#pragma once
#include <Epub.h>

#include <memory>
#include <string>
#include <vector>

#include "../../BookmarkEntry.h"
#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// Book percentage shown for a bookmark, in the reader's page model so it matches the status bar.
// Returns -1 when the reader has no figure for it; the list then shows the stored percentage.
struct BookmarkPercentFn {
  const void* ctx = nullptr;
  int (*fn)(const void* ctx, const BookmarkEntry& bookmark) = nullptr;
};

class EpubReaderBookmarksActivity final : public UiListActivity {
  // The list rides the UiListActivity scaffold (themed rows, touch routing);
  // the title keeps its legacy draw, and OptionPopup keeps its legacy overlay
  // rendering for the delete confirmation.
  std::shared_ptr<Epub> epub;
  std::string epubPath;
  BookmarkPercentFn percentFn;
  std::vector<BookmarkEntry> bookmarks;
  // Row buffers derived from `bookmarks`, rebuilt only when it changes
  // (onEnter() load, post-delete) instead of on every repaint — buildScreen()
  // used to re-compose a percentage/chapter/TOC-title subtitle string per
  // bookmark on every render (cursor move, tap flash, ...).
  std::vector<std::string> bookmarkSubtitles;
  std::vector<freeink::ui::ListItem> bookmarkRowItems;
  void rebuildBookmarkRowItems();
  bool confirmingDelete = false;
  OptionPopup confirmPopup;

 public:
  explicit EpubReaderBookmarksActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                       const std::shared_ptr<Epub>& epub, const std::string& epubPath,
                                       bool scrubOnEnter, BookmarkPercentFn percentFn = {});
  void onEnter() override;
  void render(RenderLock&&) override;

 private:
  // Set when the reader page underneath drew images: its gray charge survives a FAST
  // diff and would show through this screen. Scrubbed once on the first paint.
  const bool scrubOnEnter_;
  bool firstPaint_ = true;
  int listCount() const override { return static_cast<int>(bookmarks.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
#if FREEINK_CAP_TOUCH
  bool canSwipeDelete(int index) const override { return index >= 0 && index < listCount(); }
  void swipeDelete(int index) override;
#endif
  // Popup handling runs before everything else each pass.
  bool handleCustomInput() override;
  // Back cancels with a result; Confirm opens on release and a hold shows actions.
  bool handleButtons() override;

  // Open the selected bookmark: finishes with a ProgressChangeResult for the reader.
  void openSelectedBookmark();

  void startRename();
  void showBookmarkActions();

  // Opens the Cancel/Delete confirmation for the selected bookmark.
  void showDeleteConfirmation();

  // Delete the currently selected bookmark and persist the list
  void deleteSelectedBookmark();
};
