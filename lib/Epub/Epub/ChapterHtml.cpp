#include "ChapterHtml.h"

#include <Arduino.h>
#include <Logging.h>

#include <cstdint>
#include <functional>
#include <utility>

namespace {
// -1 when the file cannot be read.
int64_t sizeOnCard(const char* module, const std::string& path) {
  HalFile file;
  if (!Storage.openFileForRead(module, path, file)) return -1;
  return static_cast<int64_t>(file.size());
}

// The last chapter with a read error that no build has read to the end since, as a chapterId(); 0: none.
// In memory only: the card may work after a restart.
uint32_t unreadChapter = 0;

uint32_t chapterId(const std::string& path) { return static_cast<uint32_t>(std::hash<std::string>{}(path)) | 1u; }
}  // namespace

std::string ChapterHtml::cachedPath(const std::string& cachePath, const int spineIndex) {
  return cachePath + "/html/" + std::to_string(spineIndex) + ".html";
}

ChapterHtml::~ChapterHtml() {
  if (removeWhenDone && Storage.exists(filePath.c_str())) Storage.remove(filePath.c_str());
}

ChapterHtml& ChapterHtml::operator=(ChapterHtml&& other) noexcept {
  filePath = std::move(other.filePath);
  promotedPath = std::move(other.promotedPath);
  unpackedSize = other.unpackedSize;
  removeWhenDone = std::exchange(other.removeWhenDone, false);
  return *this;
}

bool ChapterHtml::open(const char* module, const std::string& cachePath, const int spineIndex, const UnpackFn unpack,
                       const void* ctx) {
  // Older firmware unpacked a vertical chapter to this file, which a power loss could leave behind.
  const std::string oldVerticalTemp = cachePath + "/.tmp_v" + std::to_string(spineIndex) + ".html";
  if (Storage.exists(oldVerticalTemp.c_str())) Storage.remove(oldVerticalTemp.c_str());

  const std::string finalPath = cachedPath(cachePath, spineIndex);
  // A power loss during the rename can leave the new name without its data.
  const bool cached = Storage.exists(finalPath.c_str());
  if (cached && sizeOnCard(module, finalPath) == 0) {
    LOG_ERR(module, "Deleting empty cached HTML %s", finalPath.c_str());
    Storage.remove(finalPath.c_str());
  } else if (cached) {
    LOG_DBG(module, "Reusing cached HTML %s", finalPath.c_str());
    filePath = finalPath;
    return true;
  }

  const std::string htmlDir = cachePath + "/html";
  const std::string tmpPath = htmlDir + "/.tmp_" + std::to_string(spineIndex) + ".html";
  Storage.mkdir(htmlDir.c_str());

  // Retry logic for SD card timing issues
  bool unpacked = false;
  for (int attempt = 0; attempt < 3 && !unpacked; attempt++) {
    if (attempt > 0) {
      LOG_DBG(module, "Retrying stream (attempt %d)...", attempt + 1);
      delay(50);
    }
    // Left by a failed attempt or a power loss.
    if (Storage.exists(tmpPath.c_str())) Storage.remove(tmpPath.c_str());

    HalFile tmpHtml;
    if (!Storage.openFileForWrite(module, tmpPath, tmpHtml)) continue;
    unpacked = unpack(ctx, tmpHtml);
    unpackedSize = static_cast<int64_t>(tmpHtml.size());
    // close() writes the last buffered sector, so a full card can fail here too.
    unpacked = tmpHtml.close() && unpacked;
    if (!unpacked && Storage.exists(tmpPath.c_str())) Storage.remove(tmpPath.c_str());
  }
  if (!unpacked) {
    LOG_ERR(module, "Failed to unpack chapter HTML after retries");
    return false;
  }
  LOG_DBG(module, "Unpacked chapter HTML to %s (%u bytes)", tmpPath.c_str(), static_cast<unsigned>(unpackedSize));

  // Before the layout, so a build that is suspended or abandoned still leaves the file for the next one.
  filePath = tmpPath;
  promotedPath = finalPath;
  removeWhenDone = true;
  promote();
  return true;
}

void ChapterHtml::readToEnd() {
  if (unreadChapter == chapterId(filePath)) unreadChapter = 0;
}

void ChapterHtml::readFailed() {
  const uint32_t chapter = chapterId(filePath);
  if (unreadChapter != chapter) {
    unreadChapter = chapter;
    return;
  }
  LOG_ERR("HTML", "Second read error, deleting %s", filePath.c_str());
  unreadChapter = 0;
  discard();
}

void ChapterHtml::promote() {
  if (promotedPath.empty()) return;
  if (!Storage.rename(filePath.c_str(), promotedPath.c_str())) {
    LOG_ERR("HTML", "Could not move %s into the cache", filePath.c_str());
    if (!Storage.exists(promotedPath.c_str())) return;
    // An SD error stopped the rename halfway. The new name is empty, or it has the data and the temp
    // name may still point to the same clusters: removing that one would free them.
    const int64_t size = sizeOnCard("HTML", promotedPath);
    if (size == 0) {
      Storage.remove(promotedPath.c_str());
      return;
    }
    if (size != unpackedSize) {
      removeWhenDone = false;
      return;
    }
  }
  filePath = std::move(promotedPath);
  promotedPath.clear();
  removeWhenDone = false;
}
