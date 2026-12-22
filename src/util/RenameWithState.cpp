#include "RenameWithState.h"

#include <CardFiles.h>
#include <DirListing.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MangaPanel.h>
#include <Memory.h>
#include <strings.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>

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

// Frees the name `aside`, which an earlier rename can have used. An old cache is of no use any more, but
// bookmarks can belong to a book that is still there.
bool freeAsideName(const std::string& aside) {
  HalFile state = Storage.open(aside.c_str());
  if (!state) return !Storage.exists(aside.c_str());
  const bool folder = state.isDirectory();
  state.close();
  if (folder) return Storage.removeDir(aside.c_str());
  const std::string kept = cardfiles::freeNameBeside(aside, "old");
  return !kept.empty() && Storage.rename(aside.c_str(), kept.c_str());
}

// FAT finds both spellings, so state under such a name needs no move.
bool sameStateName(const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) == 0; }

// Moves one state path, reporting whether it actually moved so the caller can put it back.
// A missing source is success with moved=false: not every book has a cache or a bookmark.
// What is already at `to` was left by a book that is gone, and gives way.
// `copy` leaves the state at `from` as well.
bool moveState(const std::string& from, const std::string& to, const bool copy, bool& moved, const char* tag) {
  moved = false;
  if (from.empty() || to.empty() || sameStateName(from, to) || !Storage.exists(from.c_str())) return true;
  // The rollback puts back what is under this name, so nothing from an earlier rename may be left there.
  const std::string aside = to + ASIDE_SUFFIX;
  const bool taken = Storage.exists(to.c_str());
  if (!freeAsideName(aside) || (taken && !Storage.rename(to.c_str(), aside.c_str()))) {
    LOG_ERR(tag, "Failed to set aside: %s", to.c_str());
    return false;
  }
  moved = copy ? cardfiles::copyFile(from, to) : Storage.rename(from.c_str(), to.c_str());
  if (!moved) {
    if (copy) Storage.remove(to.c_str());
    LOG_ERR(tag, "Failed to move rename state: %s -> %s", from.c_str(), to.c_str());
    if (taken) Storage.rename(aside.c_str(), to.c_str());
  }
  return moved;
}

// Reverse of a moveState that moved, used on the rollback pass. Best-effort by construction: it runs when
// something has already gone wrong.
void moveStateBack(const std::string& from, const std::string& to, const bool copied, const char* tag) {
  if (!(copied ? Storage.remove(from.c_str()) : Storage.rename(from.c_str(), to.c_str()))) {
    LOG_ERR(tag, "Failed to roll back rename state: %s -> %s", from.c_str(), to.c_str());
    return;
  }
  const std::string aside = from + ASIDE_SUFFIX;
  if (Storage.exists(aside.c_str())) Storage.rename(aside.c_str(), from.c_str());
}

// The bookmark file is named without the extension, or up to the last dot of a folder name, so "Book.epub" and
// "Book.xtc" share one, as "Vol. 1" and "Vol. 2" do. True if another book in the folder of `bookPath` has the
// same file, or if that cannot be told.
bool sharesBookmarks(const std::string& bookPath) {
  constexpr size_t NAME_BUFFER_SIZE = 768;  // a long name of 255 UTF-16 units as UTF-8
  const std::string marks = BookmarkUtil::getBookmarkPath(bookPath);
  const std::string folder = bookPath.substr(0, bookPath.rfind('/') + 1);
  const std::string folderName = folder.size() > 1 ? folder.substr(0, folder.size() - 1) : folder;
  HalFile dir = Storage.open(folderName.c_str());
  if (!dir) return Storage.exists(folderName.c_str());
  const auto name = makeUniqueNoThrow<char[]>(NAME_BUFFER_SIZE);
  if (!name) return true;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    entry.getName(name.get(), NAME_BUFFER_SIZE);
    entry.close();
    const std::string other = folder + name.get();
    if (!sameStateName(other, bookPath) && sameStateName(BookmarkUtil::getBookmarkPath(other), marks) &&
        !::bookCachePath(other, other).empty()) {
      return true;
    }
  }
  return listingCutShort(dir);
}

// True if the other form of a manga book is there: the folder "Book" and "Book.matcha" share one cache.
bool hasMangaTwin(const std::string& bookPath) {
  return manga::MangaBook::isMangaFolder(FsHelpers::hasMatchaExtension(bookPath)
                                             ? std::string(FsHelpers::stripMatchaExtension(bookPath))
                                             : bookPath + ".matcha");
}

// The bookmark name of a manga book ends at the last dot of the whole path. True if that dot is in the name of
// a folder above the book: books in other folders can then have the same bookmark file, and no listing of one
// folder finds them.
bool bookmarkNameEndsInFolder(const std::string& bookPath) {
  const std::string_view name = FsHelpers::stripMatchaExtension(bookPath);
  const size_t dot = name.rfind('.');
  return dot != std::string_view::npos && dot < name.rfind('/');
}

// Marks an old path in MovedStates: it can also be the new path of another book.
constexpr const char* OLD_NAME = "old:";

// The state one rename has moved, as hashes of its new paths, and of the old paths of bookmarks.
class MovedStates {
  std::unique_ptr<uint32_t[]> hashes;
  size_t count = 0;
  size_t capacity = 0;

  static uint32_t hashOf(const std::string& path) { return static_cast<uint32_t>(std::hash<std::string>{}(path)); }
  uint32_t* find(const std::string& path) const { return std::find(hashes.get(), hashes.get() + count, hashOf(path)); }

 public:
  // Makes room for the entries of one book. Call it before they move: false when memory is out.
  bool reserveBook() {
    if (count + 3 <= capacity) return true;
    const size_t grown = capacity ? capacity * 2 : 16;
    auto larger = makeUniqueNoThrow<uint32_t[]>(grown);
    if (!larger) return false;
    std::copy(hashes.get(), hashes.get() + count, larger.get());
    hashes = std::move(larger);
    capacity = grown;
    return true;
  }
  void add(const std::string& path) { hashes[count++] = hashOf(path); }
  bool contains(const std::string& path) const { return find(path) != hashes.get() + count; }
  // contains(), and takes it off the list.
  bool take(const std::string& path) {
    uint32_t* const entry = find(path);
    if (entry == hashes.get() + count) return false;
    *entry = hashes[--count];
    return true;
  }
};

// The path a book under `oldRoot` will have once that root becomes `newRoot`.
std::string rebase(const std::string& bookPath, const std::string& oldRoot, const std::string& newRoot) {
  if (bookPath.size() < oldRoot.size()) return bookPath;
  return newRoot + bookPath.substr(oldRoot.size());
}

// True if both paths name one file and differ in letter case only. FAT also finds a name with a dot or space
// added at the end, which is no rename.
bool isCaseChange(const std::string& oldPath, const std::string& newPath) {
  if (oldPath.size() != newPath.size() || oldPath == newPath || !Storage.exists(newPath.c_str())) return false;
  std::string storedOld;
  std::string storedNew;
  bool folder = false;
  return cardfiles::storedPath(oldPath, storedOld, folder) && cardfiles::storedPath(newPath, storedNew, folder) &&
         storedOld == storedNew;
}

// The rename of the file or folder. ClippingStore::moveBook carries every clipping store under it along.
bool renameOnCard(const std::string& oldPath, const std::string& newPath, const bool caseChange, const char* logTag) {
  if (!caseChange) return ClippingStore::moveBook(oldPath, newPath);
  const std::string between = cardfiles::freeNameBeside(oldPath, "moving");
  if (between.empty() || !ClippingStore::moveBook(oldPath, between)) return false;
  if (ClippingStore::moveBook(between, newPath)) return true;
  if (!ClippingStore::moveBook(between, oldPath)) {
    LOG_ERR(logTag, "Failed to put back %s, kept as %s", oldPath.c_str(), between.c_str());
  }
  return false;
}

}  // namespace

bool isTaken(const std::string& oldPath, const std::string& newPath) {
  return Storage.exists(newPath.c_str()) && !isCaseChange(oldPath, newPath);
}

bool renamePathWithState(const std::string& oldPath, const std::string& newPath, const char* logTag) {
  const bool caseChange = isCaseChange(oldPath, newPath);
  if (!caseChange && Storage.exists(newPath.c_str())) return false;

  // Pass 1: move every book's cache and bookmarks to the names the new path implies. Stops at the
  // first failure, and pass 1b puts back everything pass 1 moved -- all-or-nothing, so the card is
  // never left with a book's state filed under a name no book has.
  bool allMoved = true;
  bool cutShort = false;
  MovedStates moved;
  bookwalk::forEachBook(
      oldPath, 0,
      [&](const std::string& bookPath) {
        if (cutShort) return false;  // rolled back anyway: move no more
        const std::string newBookPath = rebase(bookPath, oldPath, newPath);
        const std::string oldCache = ::bookCachePath(bookPath);
        const std::string newCache = ::bookCachePath(newBookPath, bookPath);
        if (oldCache.empty()) return true;  // not a book
        const std::string oldMarks = BookmarkUtil::getBookmarkPath(bookPath);
        const std::string newMarks = BookmarkUtil::getBookmarkPath(newBookPath);
        const auto clash = [&](const std::string& from, const std::string& to) {
          return !caseChange && !sameStateName(from, to) && !moved.contains(to) && Storage.exists(from.c_str()) &&
                 Storage.exists(to.c_str());
        };
        const bool reflowable = FsHelpers::hasReflowableBookExtension(bookPath);
        const bool isManga = !reflowable && !FsHelpers::hasXtcExtension(bookPath);
        // A shared cache stays with the other form of a manga book, unless that one is in the same moved folder.
        const bool cacheStays = isManga && bookPath == oldPath && hasMangaTwin(bookPath);

        // The file under its old name now belongs to a book that was renamed before it.
        const bool oldMarksTaken = moved.contains(oldMarks);

        bool ok = moved.reserveBook();
        if (!ok) LOG_ERR(logTag, "OOM: list of moved state");
        if ((isManga && !cacheStays && clash(oldCache, newCache) && hasMangaTwin(newBookPath)) ||
            (clash(oldMarks, newMarks) &&
             ((isManga && bookmarkNameEndsInFolder(newBookPath)) || sharesBookmarks(newBookPath))) ||
            // Its bookmarks were set aside for another book of this rename.
            (oldMarksTaken && Storage.exists((oldMarks + ASIDE_SUFFIX).c_str())) ||
            // Another book of this rename had its bookmarks under that name: the rollback needs it free.
            (moved.contains(OLD_NAME + newMarks) && Storage.exists(oldMarks.c_str())) ||
            // Another book of this rename has brought its own bookmarks to that name.
            (moved.contains(newMarks) && !moved.contains(OLD_NAME + oldMarks) && Storage.exists(oldMarks.c_str()))) {
          LOG_ERR(logTag, "Another book uses the state of %s", newBookPath.c_str());
          ok = false;
        }
        bool didMove = false;
        if (ok && !cacheStays && !moved.contains(newCache)) {
          ok = moveState(oldCache, newCache, /*copy=*/false, didMove, logTag);
          if (didMove) moved.add(newCache);
        }
        // FAT finds the bookmarks under the new letter case as they are.
        if (ok && !caseChange && !oldMarksTaken && !moved.contains(newMarks)) {
          // The bookmark name of a manga folder ends at the last dot of the whole path, so books anywhere can share
          // it. For other books only the folder has to be looked at, and when that is moved, all of them move.
          const bool copy =
              Storage.exists(oldMarks.c_str()) && (isManga || (bookPath == oldPath && sharesBookmarks(bookPath)));
          ok = moveState(oldMarks, newMarks, copy, didMove, logTag);
          if (didMove) {
            moved.add(newMarks);
            moved.add(OLD_NAME + oldMarks);
          }
        }
        if (!ok) allMoved = false;
        return ok;
      },
      &cutShort);
  // A listing cut short (low heap) leaves books the walk did not reach with their state under the old name.
  if (cutShort) allMoved = false;

  const auto rollBackState = [&]() {
    bool rollbackCutShort = false;
    bookwalk::forEachBook(
        oldPath, 0,
        [&](const std::string& bookPath) {
          const std::string newBookPath = rebase(bookPath, oldPath, newPath);
          const std::string newCache = ::bookCachePath(newBookPath, bookPath);
          if (newCache.empty()) return true;  // not a book, but it can have the bookmark name of one
          const std::string newMarks = BookmarkUtil::getBookmarkPath(newBookPath);
          if (moved.take(newCache)) {
            moveStateBack(newCache, ::bookCachePath(bookPath), /*copied=*/false, logTag);
          }
          if (moved.take(newMarks)) {
            const std::string oldMarks = BookmarkUtil::getBookmarkPath(bookPath);
            moveStateBack(newMarks, oldMarks, /*copied=*/Storage.exists(oldMarks.c_str()), logTag);
          }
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
  if (!renameOnCard(oldPath, newPath, caseChange, logTag)) {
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
        if (!newCache.empty() && Storage.exists(aside.c_str())) Storage.removeDir(aside.c_str());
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

  const std::string aside = cardfiles::freeNameBeside(newPath, "replaced");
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
  // Both books can have the same cache name. It then belongs to the moved book, if that brought a cache.
  const bool reused =
      hadCache && !Storage.exists(oldCache.c_str()) && replacedCache == ::bookCachePath(newPath, newPath);
  if (!reused && !replacedCache.empty() && Storage.exists(replacedCache.c_str())) {
    Storage.removeDir(replacedCache.c_str());
  }
  return true;
}

}  // namespace renamestate
