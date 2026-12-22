#include "WebDAVFiles.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <SdCardFontRegistry.h>

#include "util/RenameWithState.h"
#include "util/TaskWatchdog.h"

namespace davfiles {
namespace {

constexpr size_t COPY_BUFFER_SIZE = 4096;
constexpr size_t NAME_BUFFER_SIZE = 768;  // a long name of 255 UTF-16 units as UTF-8

std::string parentOf(const std::string& path) { return path.substr(0, path.rfind('/')); }  // empty for the root

// `path` as the card spells it. FAT opens a name in any letter case, by its short 8.3 alias and with extra
// dots or spaces, so two paths name the same file exactly when this is equal. False when a part of the
// path does not open. `folder` tells if the last part is a folder; the root, "", is one.
bool storedPath(const std::string& path, std::string& out, bool& folder) {
  out.clear();
  folder = true;
  const auto name = makeUniqueNoThrow<char[]>(NAME_BUFFER_SIZE);
  if (!name) {
    LOG_ERR("DAV", "OOM: name buffer");
    return false;
  }
  for (size_t end = 0; end < path.size();) {
    end = path.find('/', end + 1);
    if (end == std::string::npos) end = path.size();
    HalFile entry = Storage.open(path.substr(0, end).c_str());
    if (!entry || entry.getName(name.get(), NAME_BUFFER_SIZE) == 0) {
      LOG_ERR("DAV", "Failed to read the name of %s", path.c_str());
      return false;
    }
    out += '/';
    out += name.get();
    folder = entry.isDirectory();
  }
  return true;
}

// Where a MOVE or COPY goes. `error.status` is 0 when it may go on.
struct Target {
  Reply error{0, ""};
  std::string src;  // as the card spells it
  std::string dst;  // the same for its folder, and for the file when it exists
  bool srcIsFolder = false;
  bool exists = false;
  bool sameFile = false;
};

Target findTarget(const std::string& src, const std::string& dst) {
  Target target;
  std::string parent;
  bool folder = false;
  if (!Storage.exists(src.c_str())) {
    target.error = {404, "Source not found"};
  } else if (!parentOf(dst).empty() && !Storage.exists(parentOf(dst).c_str())) {
    target.error = {409, "Destination parent does not exist"};
  } else if (!storedPath(src, target.src, target.srcIsFolder) || !storedPath(parentOf(dst), parent, folder)) {
    target.error = {500, "Failed to open source"};
  }
  if (target.error.status) return target;

  target.dst = parent + dst.substr(dst.rfind('/'));
  target.exists = Storage.exists(dst.c_str());
  if (!target.exists) return target;
  std::string stored;
  if (!storedPath(dst, stored, folder)) {
    target.error = {500, "Failed to open destination"};
  } else if (stored == target.src) {
    target.sameFile = true;
  } else {
    target.dst = stored;
    if (folder) target.error = {409, "Destination is a folder"};
  }
  return target;
}

constexpr Reply OVERWRITE_REFUSED{412, "Destination exists and Overwrite is F"};

bool copyBytes(const std::string& src, const std::string& dst) {
  const auto buffer = makeUniqueNoThrow<uint8_t[]>(COPY_BUFFER_SIZE);
  if (!buffer) {
    LOG_ERR("DAV", "OOM: copy buffer");
    return false;
  }
  HalFile in;
  HalFile out;
  if (!Storage.openFileForRead("DAV", src, in) || !Storage.openFileForWrite("DAV", dst, out)) return false;
  while (in.available()) {
    resetTaskWatchdogIfSubscribed();
    const int count = in.read(buffer.get(), COPY_BUFFER_SIZE);
    if (count <= 0 || out.write(buffer.get(), count) != static_cast<size_t>(count)) return false;
  }
  return out.close();  // writes the final size
}

}  // namespace

Reply move(const std::string& src, const std::string& dst, const bool overwrite) {
  const Target target = findTarget(src, dst);
  if (target.error.status) return target.error;
  if (target.dst.compare(0, target.src.size() + 1, target.src + "/") == 0) {
    return {403, "Cannot move a folder into itself"};
  }

  bool moved = true;
  if (target.sameFile) {
    if (target.src != target.dst) moved = renamestate::changeCaseWithState(target.src, target.dst, "DAV");
  } else {
    if (target.exists && !overwrite) return OVERWRITE_REFUSED;
    moved = renamestate::movePathWithState(target.src, target.dst, "DAV");
  }
  if (!moved) return {500, "Move failed"};
  return {target.exists ? 204 : 201, ""};
}

Reply copy(const std::string& src, const std::string& dst, const bool overwrite) {
  const Target target = findTarget(src, dst);
  if (target.error.status) return target.error;
  if (target.sameFile) return {403, "Source and destination are the same file"};
  if (target.srcIsFolder) return {403, "Cannot copy directories"};
  if (target.exists && !overwrite) return OVERWRITE_REFUSED;

  if (!prepareReplace(target.dst)) return {500, "Failed to create destination"};
  if (!copyBytes(target.src, tempPath(target.dst)) || !replaceWithTemp(target.dst)) {
    discardTemp(target.dst, target.exists);
    return {500, "Copy failed - disk full?"};
  }
  return {target.exists ? 204 : 201, ""};
}

std::string tempPath(const std::string& path) {
  return path + (SdCardFontRegistry::isInFontRoot(path.c_str()) ? ".part" : ".davtmp");
}

bool prepareReplace(const std::string& path) {
  return !SdCardFontRegistry::isInFontRoot(path.c_str()) || SdCardFontRegistry::prepareReplace(path);
}

bool replaceWithTemp(const std::string& path) {
  if (SdCardFontRegistry::isInFontRoot(path.c_str())) return SdCardFontRegistry::replaceFont(path);
  // Storage.replaceFile() would take a "<path>.bak" that the user has there for its own backup.
  const std::string temp = tempPath(path);
  if (!Storage.exists(path.c_str())) return Storage.rename(temp.c_str(), path.c_str());
  const std::string aside = renamestate::freeNameBeside(path, "replaced");
  if (aside.empty() || !Storage.rename(path.c_str(), aside.c_str())) return false;
  if (!Storage.rename(temp.c_str(), path.c_str())) {
    if (!Storage.rename(aside.c_str(), path.c_str())) {
      LOG_ERR("DAV", "Failed to put back %s, kept as %s", path.c_str(), aside.c_str());
    }
    return false;
  }
  if (!Storage.remove(aside.c_str())) LOG_ERR("DAV", "Failed to remove %s", aside.c_str());
  return true;
}

void discardTemp(const std::string& path, const bool existed) {
  if (existed && !Storage.exists(path.c_str())) return;
  if (SdCardFontRegistry::isInFontRoot(path.c_str()) && SdCardFontRegistry::isReplaceInterrupted(path)) return;
  Storage.remove(tempPath(path).c_str());
}

}  // namespace davfiles
