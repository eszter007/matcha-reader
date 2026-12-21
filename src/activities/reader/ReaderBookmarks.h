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
// "Bookmark added/removed" message, or the message that the save failed. Books are keyed by the path BookmarkFile
// takes. A toggle is removeMatching(), then add() when it removed nothing, then save().
class ReaderBookmarks {
 public:
  bool empty() const { return list.empty(); }
  bool pageBookmarked() const { return pageFlag; }
  // For code that corrects saved bookmarks in place and saves them itself (SavedVerticalTextCheck),
  // with the render lock held.
  std::vector<BookmarkEntry>& entries() { return list; }

  // Clears the list, the page flag and a failed save.
  void clear();
  // Replaces the list with the saved one, unless the file cannot be read now: then the list known
  // before stays. The page flag is left to updatePageFlag().
  void load(const std::string& bookKey);
  // A change must start from what the file holds: loads again unless the list came from the file.
  // False when the change must not be made: the file cannot be read (changeFailed()), or the file marks
  // shownPage, the page whose mark the reader shows, differently from the list held before (the flag and
  // the message then follow the file). Without shownPage, false always means the file cannot be read.
  bool readyToChange(const std::string& bookKey, const BookmarkMatch* shownPage);
  // Reads the list and sets the page flag: call it with the render lock held, or from the task that
  // changes the list.
  void updatePageFlag(const BookmarkMatch& match);
  void clearPageFlag() { pageFlag = false; }

  // Removes the bookmarks that match the page. True when it removed any.
  bool removeMatching(const BookmarkMatch& match);
  // Puts a bookmark for the shown page first in the list.
  void add(const BookmarkEntry& entry);
  // When the save fails, the list and the page flag go back to what the file holds, so the reader menu
  // offers the bookmarks the list screen reads. When the file cannot be read, the list stays as it is,
  // without the bookmark the failed toggle added.
  bool save(const std::string& bookKey, const BookmarkMatch& match);

  void showMessage();
  // The last change was not saved, or the file could not be read to make it.
  bool changeFailed() const { return saveFailed; }
  // True once, when the message has been up for durationMs: the page needs a redraw without it.
  bool expireMessage(unsigned long durationMs);
  bool messageVisible() const { return messageShown; }
  // Says whether the last change added or removed a bookmark, or could not be saved.
  StrId messageText() const {
    if (saveFailed) return StrId::STR_DICT_WRITE_FAILED;
    return lastRemoved ? StrId::STR_BOOKMARK_REMOVED : StrId::STR_BOOKMARK_ADDED;
  }

 private:
  bool marks(const BookmarkMatch& match) const;

  // Changed with the render lock held, never across SD work: the EPUB render task reads it.
  std::vector<BookmarkEntry> list;

  bool pageFlag = false;
  bool lastRemoved = false;
  bool saveFailed = false;
  bool unreadable = false;  // the file exists but could not be read: the list is not what it holds
  bool fromFile = false;    // the list is what the file held when it was last read or written
  bool messageShown = false;
  unsigned long messageTime = 0UL;
};
