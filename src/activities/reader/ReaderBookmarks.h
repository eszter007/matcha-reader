#pragma once

#include <I18nKeys.h>

#include <string>
#include <vector>

#include "BookmarkEntry.h"

// Whether a bookmark points at the page the reader shows. Each reader has its own rule.
struct BookmarkMatch {
  const void* ctx;
  bool (*matches)(const void* ctx, const BookmarkEntry& bookmark);
};

// The open book's bookmarks as a reader holds them, whether the shown page has one, and the
// "Bookmark added/removed" message. Books are keyed by the path BookmarkFile takes.
// A toggle is removeMatching(), then add() when it removed nothing, then save().
class ReaderBookmarks {
 public:
  bool empty() const { return list.empty(); }
  bool pageBookmarked() const { return pageFlag; }
  // For code that corrects saved bookmarks in place and saves them itself (SavedVerticalTextCheck).
  std::vector<BookmarkEntry>& entries() { return list; }

  // Clears the list and the page flag.
  void clear();
  // Replaces the list with the saved one. The page flag is left to updatePageFlag().
  void load(const std::string& bookKey);
  void updatePageFlag(const BookmarkMatch& match);
  void clearPageFlag() { pageFlag = false; }

  // Removes the bookmarks that match the page. True when it removed any.
  bool removeMatching(const BookmarkMatch& match);
  // Puts a bookmark for the shown page first in the list.
  void add(const BookmarkEntry& entry);
  bool save(const std::string& bookKey) const;

  void showMessage();
  // True once, when the message has been up for durationMs: the page needs a redraw without it.
  bool expireMessage(unsigned long durationMs);
  bool messageVisible() const { return messageShown; }
  // Says whether the last change added or removed a bookmark.
  StrId messageText() const { return lastRemoved ? StrId::STR_BOOKMARK_REMOVED : StrId::STR_BOOKMARK_ADDED; }

 private:
  std::vector<BookmarkEntry> list;
  bool pageFlag = false;
  bool lastRemoved = false;
  bool messageShown = false;
  unsigned long messageTime = 0UL;
};
