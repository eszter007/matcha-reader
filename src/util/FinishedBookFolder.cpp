#include "FinishedBookFolder.h"

#include <HalStorage.h>
#include <Logging.h>

#include <iterator>

#include "ClippingStore.h"
#include "CrossPointState.h"
#include "RecentBooksStore.h"
#include "sync/SyncEngine.h"
#include "util/BookInsights.h"
#include "util/BookProgress.h"
#include "util/BookmarkUtil.h"
#include "util/MangaBookmarks.h"

namespace finishedbooks {
namespace {
constexpr char READ_FOLDER[] = "/read";
}  // namespace

bool isInside(const std::string& path) {
  constexpr size_t n = sizeof(READ_FOLDER) - 1;  // without the NUL
  return path.size() > n && path.compare(0, n, READ_FOLDER) == 0 && path[n] == '/';
}

std::string freePathFor(const std::string& srcPath) {
  const size_t lastSlash = srcPath.rfind('/');
  const std::string filename = (lastSlash != std::string::npos) ? srcPath.substr(lastSlash + 1) : srcPath;

  Storage.mkdir(READ_FOLDER);
  std::string dstPath = std::string(READ_FOLDER) + "/" + filename;
  if (!Storage.exists(dstPath.c_str())) {
    return dstPath;
  }

  const size_t dotPos = filename.rfind('.');
  const std::string base = (dotPos != std::string::npos) ? filename.substr(0, dotPos) : filename;
  const std::string ext = (dotPos != std::string::npos) ? filename.substr(dotPos) : "";
  int suffix = 2;
  do {
    dstPath = std::string(READ_FOLDER) + "/" + base + " (" + std::to_string(suffix) + ")" + ext;
    suffix++;
  } while (Storage.exists(dstPath.c_str()) && suffix < 100);
  return dstPath;
}

void move(const std::string& srcPath, const std::string& dstPath, const std::string& oldCachePath) {
  LOG_INF("ERS", "Moving finished epub: %s -> %s", srcPath.c_str(), dstPath.c_str());

  // Sidecars travel with the book: a protected book separated from its key no
  // longer opens, and sync reads the plugin metadata next to the book. The book
  // goes last, with its clippings, so a failed move only has sidecars to put back.
  static constexpr const char* SIDECARS[] = {".key", ".rights", ".meta.json"};
  bool sidecarMoved[std::size(SIDECARS)] = {};
  bool ok = true;
  for (size_t i = 0; i < std::size(SIDECARS) && ok; i++) {
    const std::string from = srcPath + SIDECARS[i];
    if (!Storage.exists(from.c_str())) continue;
    const std::string to = dstPath + SIDECARS[i];
    ok = sidecarMoved[i] = Storage.rename(from.c_str(), to.c_str());
    if (!ok) LOG_ERR("ERS", "Failed to move sidecar %s -> %s", from.c_str(), to.c_str());
  }
  if (ok && !ClippingStore::moveBook(srcPath, dstPath)) {
    LOG_ERR("ERS", "Failed to move finished book and clippings to '/Read' folder");
    ok = false;
  }
  if (!ok) {
    for (size_t i = 0; i < std::size(SIDECARS); i++) {
      if (sidecarMoved[i] && !Storage.rename((dstPath + SIDECARS[i]).c_str(), (srcPath + SIDECARS[i]).c_str())) {
        LOG_ERR("ERS", "Failed to put back sidecar %s%s", srcPath.c_str(), SIDECARS[i]);
      }
    }
    return;
  }

  // The cache folder name includes the path hash, so it must be re-keyed.
  // A rename target: no old-style folder at dstPath may be moved onto this name first.
  const std::string newCachePath = bookCachePath(dstPath, dstPath);
  bool cacheMoved = false;
  if (!oldCachePath.empty() && Storage.exists(oldCachePath.c_str())) {
    cacheMoved = Storage.rename(oldCachePath.c_str(), newCachePath.c_str());
    if (!cacheMoved) {
      LOG_ERR("ERS", "Failed to rename cache dir %s -> %s (non-fatal)", oldCachePath.c_str(), newCachePath.c_str());
    }
  }

  // Bookmarks are stored under the book's path. Like the cache, a failed move
  // is not fatal: the book is already in place.
  const std::string oldBookmarkPath = BookmarkUtil::getBookmarkPath(srcPath);
  const std::string newBookmarkPath = BookmarkUtil::getBookmarkPath(dstPath);
  if (Storage.exists(oldBookmarkPath.c_str()) &&
      (Storage.exists(newBookmarkPath.c_str()) || !mangabookmarks::giveCopies(srcPath, "ERS") ||
       !Storage.rename(oldBookmarkPath.c_str(), newBookmarkPath.c_str()))) {
    LOG_ERR("ERS", "Failed to move bookmarks %s -> %s (non-fatal)", oldBookmarkPath.c_str(), newBookmarkPath.c_str());
  }

  RECENT_BOOKS.updatePath(srcPath, dstPath, oldCachePath, cacheMoved ? newCachePath : oldCachePath);
  // Insights are filed under the book path as well.
  bookinsights::followMove(srcPath, dstPath);
  syncEngine::sleepBookMoved(srcPath, dstPath);
  if (APP_STATE.openEpubPath == srcPath) {
    APP_STATE.openEpubPath = dstPath;
    APP_STATE.saveToFile();
  }
}

}  // namespace finishedbooks
