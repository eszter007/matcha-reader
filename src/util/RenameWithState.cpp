#include "RenameWithState.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MangaPanel.h>

#include <functional>
#include <vector>

#include "ClippingStore.h"
#include "RecentBooksStore.h"
#include "util/BookInsights.h"
#include "util/BookProgress.h"
#include "util/BookWalk.h"
#include "util/BookmarkUtil.h"

namespace renamestate {
namespace {

// State found under a book's new name waits under this suffix until the rename is done.
constexpr const char* ASIDE_SUFFIX = ".replaced";

bool removeState(const std::string& path) {
  HalFile state = Storage.open(path.c_str());
  const bool folder = state && state.isDirectory();
  if (state) state.close();
  return folder ? Storage.removeDir(path.c_str()) : Storage.remove(path.c_str());
}

// Moves one state path, reporting whether it actually moved so the caller can put it back.
// A missing source is success with moved=false: not every book has a cache or a bookmark.
// What is already at `to` was left by a book that is gone, and gives way.
bool moveState(const std::string& from, const std::string& to, bool& moved, const char* tag) {
  moved = false;
  if (from.empty() || to.empty() || from == to || !Storage.exists(from.c_str())) return true;
  const std::string aside = to + ASIDE_SUFFIX;
  const bool taken = Storage.exists(to.c_str());
  if (taken && ((Storage.exists(aside.c_str()) && !removeState(aside)) || !Storage.rename(to.c_str(), aside.c_str()))) {
    LOG_ERR(tag, "Failed to set aside: %s", to.c_str());
    return false;
  }
  moved = Storage.rename(from.c_str(), to.c_str());
  if (!moved) {
    LOG_ERR(tag, "Failed to move rename state: %s -> %s", from.c_str(), to.c_str());
    if (taken) Storage.rename(aside.c_str(), to.c_str());
  }
  return moved;
}

// Reverse of moveState, used on the rollback pass. Best-effort by construction: it runs when
// something has already gone wrong, and a path that never moved simply is not there.
void moveStateBack(const std::string& from, const std::string& to, const char* tag) {
  if (from.empty() || to.empty() || from == to || !Storage.exists(from.c_str())) return;
  if (!Storage.rename(from.c_str(), to.c_str())) {
    LOG_ERR(tag, "Failed to roll back rename state: %s -> %s", from.c_str(), to.c_str());
    return;
  }
  const std::string aside = from + ASIDE_SUFFIX;
  if (Storage.exists(aside.c_str())) Storage.rename(aside.c_str(), from.c_str());
}

// The bookmark file is named without the extension, so "Book.epub" and "Book.xtc" share one. True if such
// a second book is at the new name: its bookmarks must not give way.
bool sharesBookmarks(const std::string& bookPath) {
  const std::string stem = bookPath.substr(0, bookPath.rfind('.'));
  for (const char* extension : {".epub", ".txt", ".md", ".xtc", ".xtch", ".matcha", ""}) {
    if (Storage.exists((stem + extension).c_str())) return true;
  }
  return false;
}

// The path a book under `oldRoot` will have once that root becomes `newRoot`.
std::string rebase(const std::string& bookPath, const std::string& oldRoot, const std::string& newRoot) {
  if (bookPath.size() < oldRoot.size()) return bookPath;
  return newRoot + bookPath.substr(oldRoot.size());
}

}  // namespace

std::string freeNameBeside(const std::string& path, const char* mark) {
  size_t end = path.rfind('.');
  if (end == std::string::npos || end < path.rfind('/')) end = path.size();
  for (char digit = '0'; digit <= '9'; digit++) {
    std::string name = path.substr(0, end) + "." + mark;
    if (digit != '0') name += digit;
    name += path.substr(end);
    if (!Storage.exists(name.c_str())) return name;
  }
  return {};
}

bool renamePathWithState(const std::string& oldPath, const std::string& newPath, const char* logTag) {
  // Pass 1: move every book's cache and bookmarks to the names the new path implies. Stops at the
  // first failure, and pass 1b puts back everything pass 1 moved -- all-or-nothing, so the card is
  // never left with a book's state filed under a name no book has.
  bool allMoved = true;
  bool cutShort = false;
  std::vector<bool> moved;  // two per book the walk reached: cache, bookmarks
  moved.reserve(64);
  bookwalk::forEachBook(
      oldPath, 0,
      [&](const std::string& bookPath) {
        if (cutShort) return false;  // rolled back anyway: move no more
        const std::string newBookPath = rebase(bookPath, oldPath, newPath);
        const std::string oldCache = ::bookCachePath(bookPath);
        const std::string newCache = ::bookCachePath(newBookPath, bookPath);
        bool cacheMoved = false;
        bool marksMoved = false;
        bool ok = moveState(oldCache, newCache, cacheMoved, logTag);
        if (ok && FsHelpers::hasReflowableBookExtension(bookPath)) {
          const std::string oldMarks = BookmarkUtil::getBookmarkPath(bookPath);
          const std::string newMarks = BookmarkUtil::getBookmarkPath(newBookPath);
          if (oldMarks != newMarks && Storage.exists(oldMarks.c_str()) && Storage.exists(newMarks.c_str()) &&
              sharesBookmarks(newBookPath)) {
            LOG_ERR(logTag, "Another book uses %s", newMarks.c_str());
            ok = false;
          } else {
            ok = moveState(oldMarks, newMarks, marksMoved, logTag);
          }
        }
        moved.push_back(cacheMoved);
        moved.push_back(marksMoved);
        if (!ok) allMoved = false;
        return ok;
      },
      &cutShort);
  // A listing cut short (low heap) leaves books the walk did not reach with their state under the old name.
  if (cutShort) allMoved = false;

  const auto rollBackState = [&]() {
    bool rollbackCutShort = false;
    size_t next = 0;  // the same walk as above, so the same order, unless it is cut short
    bookwalk::forEachBook(
        oldPath, 0,
        [&](const std::string& bookPath) {
          if (!rollbackCutShort && next >= moved.size()) return false;
          const std::string newBookPath = rebase(bookPath, oldPath, newPath);
          if (rollbackCutShort || moved[next]) {
            moveStateBack(::bookCachePath(newBookPath, bookPath), ::bookCachePath(bookPath), logTag);
          }
          if (rollbackCutShort ? FsHelpers::hasReflowableBookExtension(bookPath) : moved[next + 1]) {
            moveStateBack(BookmarkUtil::getBookmarkPath(newBookPath), BookmarkUtil::getBookmarkPath(bookPath), logTag);
          }
          next += 2;
          return true;
        },
        &rollbackCutShort);
    if (rollbackCutShort) LOG_ERR(logTag, "Rollback walk of %s cut short: some state may stay moved", oldPath.c_str());
  };

  if (!allMoved) {
    rollBackState();
    return false;
  }

  // Pass 2: the rename itself, last -- while it is still undone, the walk above can re-derive
  // every book path from oldPath. Once it succeeds there is nothing left that can fail.
  // ClippingStore::moveBook renames the path and carries every clipping store under it along.
  if (!ClippingStore::moveBook(oldPath, newPath)) {
    LOG_ERR(logTag, "Failed to rename: %s -> %s", oldPath.c_str(), newPath.c_str());
    rollBackState();
    return false;
  }

  // Pass 3: recents, and the caches that gave way. The walk now has to run over the NEW path, and
  // reports the new book paths, so each entry is mapped back to find what it used to be.
  bool recentsCutShort = false;
  bookwalk::forEachBook(
      newPath, 0,
      [&](const std::string& newBookPath) {
        const std::string oldBookPath = rebase(newBookPath, newPath, oldPath);
        const std::string newCache = ::bookCachePath(newBookPath, newBookPath);
        RECENT_BOOKS.updatePath(oldBookPath, newBookPath, ::bookCachePath(oldBookPath, newBookPath), newCache);
        // Bookmarks that gave way stay under their other name: "/a/b.epub" and "/a_b.epub" share a file too.
        const std::string aside = newCache + ASIDE_SUFFIX;
        if (!newCache.empty() && Storage.exists(aside.c_str())) removeState(aside);
        return true;
      },
      &recentsCutShort);
  if (recentsCutShort) LOG_ERR(logTag, "Recents walk of %s cut short", newPath.c_str());
  // Pass 4: insights, which are filed under the book path too.
  bookinsights::followMove(oldPath, newPath);
  return true;
}

bool movePathWithState(const std::string& oldPath, const std::string& newPath, const char* logTag) {
  if (!Storage.exists(newPath.c_str())) return renamePathWithState(oldPath, newPath, logTag);

  // Read while the file is there: the cache name comes from its size and date.
  const std::string replacedCache = ::bookCachePath(newPath);
  const std::string oldCache = ::bookCachePath(oldPath);
  const bool hadCache = !oldCache.empty() && Storage.exists(oldCache.c_str());

  const std::string aside = freeNameBeside(newPath, "replaced");
  if (aside.empty() || !ClippingStore::moveBook(newPath, aside)) return false;
  if (!renamePathWithState(oldPath, newPath, logTag)) {
    if (!ClippingStore::moveBook(aside, newPath)) {
      LOG_ERR(logTag, "Failed to put back %s, kept as %s", newPath.c_str(), aside.c_str());
    }
    return false;
  }

  // The move stands: a leftover that cannot be removed only takes space.
  if (!Storage.remove(aside.c_str())) LOG_ERR(logTag, "Failed to remove %s", aside.c_str());
  ClippingStore::deleteForFilePath(aside, "epub");
  // Both books can have the same cache name. It then belongs to the moved book, if that had a cache.
  const bool reused = hadCache && replacedCache == ::bookCachePath(newPath, newPath);
  if (!reused && !replacedCache.empty() && Storage.exists(replacedCache.c_str())) {
    Storage.removeDir(replacedCache.c_str());
  }
  return true;
}

bool changeCaseWithState(const std::string& oldPath, const std::string& newPath, const char* logTag) {
  const std::string between = freeNameBeside(oldPath, "moving");
  if (between.empty() || !renamePathWithState(oldPath, between, logTag)) return false;
  if (renamePathWithState(between, newPath, logTag)) return true;
  if (!renamePathWithState(between, oldPath, logTag)) {
    LOG_ERR(logTag, "Failed to put back %s, kept as %s", oldPath.c_str(), between.c_str());
  }
  return false;
}

}  // namespace renamestate
