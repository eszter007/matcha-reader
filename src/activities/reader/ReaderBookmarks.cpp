#include "ReaderBookmarks.h"

#include <Arduino.h>

#include <algorithm>

#include "util/BookmarkFile.h"

void ReaderBookmarks::clear() {
  list.clear();
  pageFlag = false;
  saveFailed = false;
}

void ReaderBookmarks::load(const std::string& bookKey) {
  BookmarkFile::load(bookKey, list);
  saveFailed = false;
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
  if (!saveFailed) return true;
  std::vector<BookmarkEntry> saved;
  if (BookmarkFile::load(bookKey, saved)) {
    list = std::move(saved);
  } else if (!lastRemoved && !list.empty()) {
    list.erase(list.begin());  // the bookmark add() put first
  }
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
