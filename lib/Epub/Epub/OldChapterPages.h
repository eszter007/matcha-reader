#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <cstdint>
#include <string>

#include "BestEffortMark.h"

// The saved chapter that a new layout is to replace. It waits under another name until the new one is saved, and is put
// back when that does not happen. Its best_effort_mark stays beside it.
class OldChapterPages {
 public:
  explicit OldChapterPages(const std::string& chapterFile) : chapterFile(chapterFile) {}
  ~OldChapterPages() {
    if (held_) putBack();
  }
  OldChapterPages(const OldChapterPages&) = delete;
  OldChapterPages& operator=(const OldChapterPages&) = delete;

  static std::string pathFor(const std::string& chapterFile) { return chapterFile + ".old"; }

  // After a power loss during the new layout. The chapter file is then missing or unfinished.
  void recover() const {
    if (!held_ && Storage.exists(pathFor(chapterFile).c_str())) putBack();
  }

  // largestBlock: what this try has, for buildFailed(). False when the card refused; the chapter file is then still
  // in place.
  bool setAside(const uint32_t largestBlock) {
    held_ = Storage.rename(chapterFile.c_str(), pathFor(chapterFile).c_str());
    largestBlock_ = largestBlock;
    if (!held_) LOG_ERR("OCP", "Could not set the old pages aside");
    return held_;
  }
  bool held() const { return held_; }

  // The next try waits for clearly more memory than this one had. Not for a layout that was only interrupted. Call it
  // once the layout's memory is free: it opens a file.
  void buildFailed() const {
    if (held_) best_effort_mark::write("OCP", chapterFile, largestBlock_);
  }

  // The new pages are saved.
  void discard() {
    held_ = false;
    removeFile();
  }

  // The section deletes its chapter file, whose pages cannot be read. The old ones stay when this section waits for
  // new ones; otherwise nothing of the chapter is left.
  void cacheCleared() const {
    if (held_) {
      buildFailed();
    } else {
      best_effort_mark::remove(chapterFile);
      removeFile();
    }
  }

 private:
  void removeFile() const {
    const std::string path = pathFor(chapterFile);
    if (Storage.exists(path.c_str())) Storage.remove(path.c_str());
  }
  void putBack() const {
    const std::string path = pathFor(chapterFile);
    if (!Storage.exists(path.c_str())) return;  // the book's cache was deleted
    if (Storage.exists(chapterFile.c_str())) Storage.remove(chapterFile.c_str());
    if (!Storage.rename(path.c_str(), chapterFile.c_str())) LOG_ERR("OCP", "Could not put the old pages back");
  }

  const std::string& chapterFile;
  uint32_t largestBlock_ = 0;
  bool held_ = false;
};
