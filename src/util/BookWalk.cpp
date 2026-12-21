#include "BookWalk.h"

#include <DirListing.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <MangaPanel.h>

namespace bookwalk {

namespace {
// Deepest folder nesting this will walk: the Library's, so a whole-card walk finds the same
// books. The bound exists so a malformed tree cannot recurse without end.
constexpr int MAX_DEPTH = library::LIBRARY_MAX_DEPTH;
}  // namespace

bool forEachBook(const std::string& path, const int depth, const std::function<bool(const std::string&)>& fn,
                 bool* cutShort) {
  if (depth > MAX_DEPTH) return true;
  HalFile entry = Storage.open(path.c_str());
  if (!entry) {
    // Below the start the folder was just listed, so a failed open is the heap, not a missing folder.
    // At the start, a path that is there but does not open is the heap too.
    if (cutShort && (depth > 0 || Storage.exists(path.c_str()))) *cutShort = true;
    return true;
  }
  if (!entry.isDirectory()) {
    entry.close();
    return fn(path);
  }
  if (manga::MangaBook::isMangaFolder(path)) {
    entry.close();
    return fn(path);
  }
  bool ok = true;
  for (auto child = entry.openNextFile(); child && ok; child = entry.openNextFile()) {
    char nameBuf[256];
    child.getName(nameBuf, sizeof(nameBuf));
    const bool childIsDir = child.isDirectory();
    child.close();
    if (nameBuf[0] == '\0' || nameBuf[0] == '.') continue;  // skip dotfiles and the cache dir
    std::string childPath = path;
    if (childPath.back() != '/') childPath += '/';
    childPath += nameBuf;
    ok = childIsDir ? forEachBook(childPath, depth + 1, fn, cutShort) : fn(childPath);
  }
  if (ok && listingCutShort(entry)) {
    LOG_ERR("WALK", "listing of %s cut short", path.c_str());
    if (cutShort) *cutShort = true;
  }
  entry.close();
  return ok;
}

}  // namespace bookwalk
