#include "ReaderBookmarks.h"

#include <Arduino.h>

#include <algorithm>

#include "util/BookmarkFile.h"

void ReaderBookmarks::clear() {
  list.clear();
  pageFlag = false;
  saveFailed = false;
  unreadable = false;
  fromFile = false;
}

void ReaderBookmarks::load(const std::string& bookKey) {
  const auto loaded = BookmarkFile::loadChecked(bookKey, list);
  fromFile = loaded == BookmarkFile::Loaded::Ok;
  unreadable = loaded == BookmarkFile::Loaded::Unreadable;
  saveFailed = false;
}

bool ReaderBookmarks::readyToChange(const std::string& bookKey, const BookmarkMatch* shownPage) {
  saveFailed = false;
  // A card error can also look like no file at all: only a list read from the file is trusted.
  if (fromFile) return true;
  if (shownPage) updatePageFlag(*shownPage);  // the mark the page shows, from the list held now
  const bool shown = pageFlag;
  load(bookKey);
  if (unreadable) {
    saveFailed = true;
    return false;
  }
  if (!shownPage) return true;
  updatePageFlag(*shownPage);
  if (pageFlag == shown) return true;
  lastRemoved = !pageFlag;
  return false;
}

void ReaderBookmarks::updatePageFlag(const BookmarkMatch& match) {
  pageFlag = std::any_of(list.begin(), list.end(), [&](const BookmarkEntry& b) { return match.matches(match.ctx, b); });
}

bool ReaderBookmarks::removeMatching(const BookmarkMatch& match) {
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
