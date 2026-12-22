#include "WebDAVFiles.h"

#include <CardFiles.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SdCardFontRegistry.h>

#include "util/RenameWithState.h"
#include "util/TaskWatchdog.h"

namespace davfiles {
namespace {

std::string parentOf(const std::string& path) { return path.substr(0, path.rfind('/')); }  // empty for the root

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
  } else if (!cardfiles::storedPath(src, target.src, target.srcIsFolder) ||
             !cardfiles::storedPath(parentOf(dst), parent, folder)) {
    target.error = {500, "Failed to open source"};
  }
  if (target.error.status) return target;

  target.dst = parent + dst.substr(dst.rfind('/'));
  target.exists = Storage.exists(dst.c_str());
  if (!target.exists) return target;
  std::string stored;
  if (!cardfiles::storedPath(dst, stored, folder)) {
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

}  // namespace

Reply move(const std::string& src, const std::string& dst, const bool overwrite) {
  const Target target = findTarget(src, dst);
  if (target.error.status) return target.error;
  if (target.dst.compare(0, target.src.size() + 1, target.src + "/") == 0) {
    return {403, "Cannot move a folder into itself"};
  }

  bool moved = true;
  if (target.sameFile) {
    if (target.src != target.dst) moved = renamestate::renamePathWithState(target.src, target.dst, "DAV");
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
  const bool existed = Storage.exists(target.dst.c_str());  // the font just restored counts
  if (!cardfiles::copyFile(target.src, tempPath(target.dst), resetTaskWatchdogIfSubscribed) ||
      !replaceWithTemp(target.dst)) {
    discardTemp(target.dst, existed);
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
  return cardfiles::replaceFile(tempPath(path), path);
}

void discardTemp(const std::string& path, const bool existed) {
  if (existed && !Storage.exists(path.c_str())) return;
  // Without a font before, a .bak file is the user's own, and a .part file left here would make it the font.
  if (existed && SdCardFontRegistry::isInFontRoot(path.c_str()) && SdCardFontRegistry::isReplaceInterrupted(path)) {
    return;
  }
  Storage.remove(tempPath(path).c_str());
}

}  // namespace davfiles
