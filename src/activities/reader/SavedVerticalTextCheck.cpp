#include "SavedVerticalTextCheck.h"

#include <Arduino.h>
#include <Epub/VerticalSection.h>
#include <Logging.h>

#include "ClippingStore.h"
#include "VerticalTextSearch.h"
#include "util/BookmarkFile.h"

namespace {
// Headroom left behind a highlight's text, so reading it never takes the last usable block.
constexpr uint32_t TEXT_MARGIN = 2048;
}  // namespace

void SavedVerticalTextCheck::save(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks) {
  if (clippingsChanged_ && !CLIPPINGS.saveToFile()) LOG_ERR("SVT", "Could not save checked highlights");
  if (bookmarksChanged_ && !BookmarkFile::save(bookPath, bookmarks)) LOG_ERR("SVT", "Could not save checked bookmarks");
  clippingsChanged_ = bookmarksChanged_ = false;
}

void SavedVerticalTextCheck::step(const VerticalSection& section, const int spine, const std::string& bookPath,
                                  std::vector<BookmarkEntry>& bookmarks) {
  using verticalTextSearch::Found;
  if (doneSpine_ == spine) return;
  if (spine_ != spine) {
    save(bookPath, bookmarks);
    spine_ = spine;
  }
  // The chapter cannot be checked now (text may be missing, a low heap, a page that cannot be read): what is
  // checked so far is saved, the rest waits for the next visit.
  const auto stop = [&] {
    save(bookPath, bookmarks);
    doneSpine_ = spine;
    spine_ = -1;
  };
  // Text missing from the pages would look like text that is not there.
  if (section.textMayBeIncomplete()) return stop();

  for (size_t i = 0; i < CLIPPINGS.clippingCount(); i++) {
    const Clipping* clipping = CLIPPINGS.clippingAt(i);
    if (!clipping || clipping->offsetsChecked || clipping->spineIndex != spine || clipping->startOffset == UINT32_MAX) {
      continue;
    }
    // Up to CLIPPING_TEXT_MAX bytes, once per highlight that was never checked. std::string's allocation aborts
    // when it fails, so a heap without room waits for the next visit.
    if (ESP.getMaxAllocHeap() < clipping->textLength + TEXT_MARGIN) return stop();
    std::string text;
    if (!CLIPPINGS.readClippingText(i, text)) return stop();
    verticalTextSearch::Range range;
    const Found found = verticalTextSearch::find(section, text, clipping->startOffset, range);
    if (found == Found::Unreadable) return stop();
    if (found == Found::Yes && range.start != clipping->startOffset) {
      LOG_DBG("SVT", "Highlight %u moved from %u to %u", static_cast<unsigned>(i),
              static_cast<unsigned>(clipping->startOffset), static_cast<unsigned>(range.start));
      CLIPPINGS.setOffsetsChecked(i, range.start, range.end);
    } else {
      CLIPPINGS.setOffsetsChecked(i, clipping->startOffset, clipping->endOffset);
    }
    clippingsChanged_ = true;
    return;
  }

  for (BookmarkEntry& bookmark : bookmarks) {
    if (bookmark.offsetChecked || !bookmark.hasVisibleTextOffset || bookmark.computedSpineIndex != spine) continue;
    // A bookmark without a summary (an image page) has no text to look for and keeps its offset.
    if (!bookmark.summary.empty()) {
      verticalTextSearch::Range range;
      const Found found = verticalTextSearch::find(section, bookmark.summary, bookmark.visibleTextOffset, range);
      if (found == Found::Unreadable) return stop();
      if (found == Found::Yes) bookmark.visibleTextOffset = range.start;
    }
    bookmark.offsetChecked = true;
    bookmarksChanged_ = true;
    return;
  }
  save(bookPath, bookmarks);
  doneSpine_ = spine;
}
