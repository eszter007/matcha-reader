#pragma once

#include <HalStorage.h>
#include <Logging.h>
#include <Serialization.h>

#include <cstdint>
#include <string>

// A small file beside a saved chapter that was laid out on a low heap, without all of its CSS or text. It holds the
// largest free block of that time, so a later open lays the chapter out again only when there is clearly more room.
namespace best_effort_mark {

// How much more room there must be: enough that the same shortage is unlikely to come back.
inline constexpr uint32_t RETRY_MARGIN = 16 * 1024;

inline std::string pathFor(const std::string& chapterFile) { return chapterFile + ".deg"; }

inline bool exists(const std::string& chapterFile) { return Storage.exists(pathFor(chapterFile).c_str()); }

inline void write(const char* module, const std::string& chapterFile, const uint32_t largestBlock) {
  HalFile mark;
  if (Storage.openFileForWrite(module, pathFor(chapterFile), mark)) serialization::writePod(mark, largestBlock);
}

inline void remove(const std::string& chapterFile) {
  if (exists(chapterFile)) Storage.remove(pathFor(chapterFile).c_str());
}

// Whether the chapter is marked and `largestBlock` is clearly more than its build had.
inline bool worthRetry(const char* module, const std::string& chapterFile, const uint32_t largestBlock) {
  if (!exists(chapterFile)) return false;
  uint32_t before = 0;
  HalFile mark;
  // Empty when its write was interrupted: then the figure is 0, and any open has more room.
  const bool known = Storage.openFileForRead(module, pathFor(chapterFile), mark) &&
                     (mark.fileSize() < sizeof(before) || serialization::readPod(mark, before));
  if (!known || largestBlock < before + RETRY_MARGIN) return false;
  LOG_INF(module, "Best-effort cache built at maxAlloc=%u; now %u, rebuilding", before, largestBlock);
  return true;
}

}  // namespace best_effort_mark
