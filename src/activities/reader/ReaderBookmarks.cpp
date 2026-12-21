#include "ReaderBookmarks.h"

#include <Arduino.h>

#include <algorithm>

#include "activities/RenderLock.h"
#include "util/BookmarkFile.h"

void ReaderBookmarks::clear() {
  {
    RenderLock lock;
    list.clear();
    pageFlag = false;
  }
  saveFailed = false;
  unreadable = false;
  fromFile = false;
}

void ReaderBookmarks::load(const std::string& bookKey) {
  // Read into a new list, so the render task never sees one half filled.
  std::vector<BookmarkEntry> fresh;
  const auto loaded = BookmarkFile::loadChecked(bookKey, fresh);
  fromFile = loaded == BookmarkFile::Loaded::Ok;
  unreadable = loaded == BookmarkFile::Loaded::Unreadable;
  saveFailed = false;
  if (unreadable) return;  // the last list known stays: the file may still hold it
  RenderLock lock;
  list = std::move(fresh);
}

bool ReaderBookmarks::readyToChange(const std::string& bookKey, const BookmarkMatch* shownPage) {
  saveFailed = false;
  // A card error can also look like no file at all: only a list read from the file is trusted.
  if (fromFile) return true;
  const bool shown = shownPage && marks(*shownPage);  // the mark the page shows, from the list held now
  load(bookKey);
  if (unreadable) {
    saveFailed = true;
    return false;
  }
  if (!shownPage) return true;
  const bool marked = marks(*shownPage);
  if (marked == shown) return true;
  {
    RenderLock lock;
    pageFlag = marked;
  }
  lastRemoved = !marked;
  return false;
}

bool ReaderBookmarks::marks(const BookmarkMatch& match) const {
  return std::any_of(list.begin(), list.end(), [&](const BookmarkEntry& b) { return match.matches(match.ctx, b); });
}

void ReaderBookmarks::updatePageFlag(const BookmarkMatch& match) { pageFlag = marks(match); }

bool ReaderBookmarks::removeMatching(const BookmarkMatch& match) {
  RenderLock lock;
  const size_t countBefore = list.size();
  list.erase(
      std::remove_if(list.begin(), list.end(), [&](const BookmarkEntry& b) { return match.matches(match.ctx, b); }),
      list.end());
  if (list.size() == countBefore) return false;
  lastRemoved = true;
  pageFlag = false;
  return true;
}

void ReaderBookmarks::add(const BookmarkEntry& entry) {
  RenderLock lock;
  list.insert(list.begin(), entry);
  lastRemoved = false;
  pageFlag = true;
}

bool ReaderBookmarks::save(const std::string& bookKey, const BookmarkMatch& match) {
  saveFailed = !BookmarkFile::save(bookKey, list);
  fromFile = !saveFailed;
  if (!saveFailed) return true;
  std::vector<BookmarkEntry> saved;
  const auto loaded = BookmarkFile::loadChecked(bookKey, saved);
  RenderLock lock;
  if (loaded == BookmarkFile::Loaded::Ok) {
    list = std::move(saved);
    fromFile = true;
  } else if (!lastRemoved && !list.empty()) {
    list.erase(list.begin());  // the bookmark add() put first
  }
  unreadable = loaded == BookmarkFile::Loaded::Unreadable;
  updatePageFlag(match);
  return false;
}

void ReaderBookmarks::showMessage() {
  messageShown = true;
  messageTime = millis();
}

bool ReaderBookmarks::expireMessage(const unsigned long durationMs) {
  if (!messageShown || millis() - messageTime < durationMs) return false;
  messageShown = false;
  return true;
}
