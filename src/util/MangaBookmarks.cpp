#include "MangaBookmarks.h"

#include <CardFiles.h>
#include <DirListing.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MangaPanel.h>
#include <Memory.h>
#include <strings.h>

#include <cstring>

#include "util/BookWalk.h"
#include "util/BookmarkUtil.h"

namespace mangabookmarks {
namespace {

// True if there is a file at `path`, or a complete one that a stopped Storage.writeFile() left beside it.
bool hasFile(const std::string& path) {
  if (Storage.exists(path.c_str()) || Storage.exists((path + ".bak").c_str())) return true;
  HalFile file;
  if (!Storage.exists((path + ".tmp").c_str()) || !Storage.openFileForRead("BKM", path + ".tmp", file)) return false;
  char last = 0;
  return file.size() > 0 && file.seek(file.size() - 1) && file.read(&last, 1) == 1 && last == '}';
}

bool beginsWithOwnKey(const std::string& path) {
  char start[2 + sizeof(OWN_KEY)] = {};  // {"own"
  HalFile file;
  if (!Storage.openFileForRead("BKM", path, file)) return false;
  return file.read(start, sizeof(start)) == static_cast<int>(sizeof(start)) && memcmp(start, "{\"", 2) == 0 &&
         memcmp(start + 2, OWN_KEY, sizeof(OWN_KEY) - 1) == 0 && start[sizeof(start) - 1] == '"';
}

}  // namespace

std::string sharedFile(const std::string& bookPath) {
  std::string old = BookmarkUtil::getOldMangaBookmarkPath(bookPath);
  if (!old.empty() && (!Storage.exists(old.c_str()) || beginsWithOwnKey(old))) old.clear();
  return old;
}

bool takeOwnCopy(const std::string& bookPath, const char* tag) {
  const std::string old = sharedFile(bookPath);
  if (old.empty()) return true;
  const std::string own = BookmarkUtil::getBookmarkPath(bookPath);
  if (hasFile(own) || !manga::MangaBook::isMangaFolder(bookPath)) return true;
  // Under another name until it is complete: a cut copy would hide the old file.
  const std::string copy = own + ".copy";
  if (cardfiles::copyFile(old, copy) && Storage.rename(copy.c_str(), own.c_str())) return true;
  LOG_ERR(tag, "Failed to copy bookmarks: %s -> %s", old.c_str(), own.c_str());
  Storage.remove(copy.c_str());
  return false;
}

bool giveCopies(const std::string& bookPath, const char* tag) {
  constexpr size_t NAME_BUFFER_SIZE = 768;  // a long name of 255 UTF-16 units as UTF-8
  const std::string marks = BookmarkUtil::getBookmarkPath(bookPath);
  if (!Storage.exists(marks.c_str()) || beginsWithOwnKey(marks)) return true;

  // The volumes are at or below folders beside the book that begin with its name and a dot.
  const size_t slash = bookPath.rfind('/');
  const std::string folder = bookPath.substr(0, slash + 1);
  std::string start(FsHelpers::stripMatchaExtension(bookPath).substr(folder.size()));
  if (FsHelpers::hasReflowableBookExtension(bookPath) || FsHelpers::hasXtcExtension(bookPath)) {
    start.resize(start.rfind('.'));
  }
  start += '.';

  const std::string folderName = folder.size() > 1 ? folder.substr(0, folder.size() - 1) : "/";
  HalFile dir = Storage.open(folderName.c_str());
  if (!dir) return !Storage.exists(folderName.c_str());
  const auto name = makeUniqueNoThrow<char[]>(NAME_BUFFER_SIZE);
  if (!name) {
    LOG_ERR(tag, "OOM: name buffer");
    return false;
  }
  bool ok = true;
  for (auto entry = dir.openNextFile(); entry && ok; entry = dir.openNextFile()) {
    entry.getName(name.get(), NAME_BUFFER_SIZE);
    const bool mayBeManga = entry.isDirectory() || FsHelpers::hasMatchaExtension(name.get());
    entry.close();
    if (!mayBeManga || strncasecmp(name.get(), start.c_str(), start.size()) != 0) continue;
    bool cutShort = false;
    ok = bookwalk::forEachBook(
        folder + name.get(), 1,
        [&](const std::string& volume) {
          const std::string old = BookmarkUtil::getOldMangaBookmarkPath(volume);
          return strcasecmp(old.c_str(), marks.c_str()) != 0 || takeOwnCopy(volume, tag);
        },
        &cutShort);
    ok = ok && !cutShort;
  }
  return ok && !listingCutShort(dir);
}

}  // namespace mangabookmarks
