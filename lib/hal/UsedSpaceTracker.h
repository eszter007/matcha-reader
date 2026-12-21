#pragma once

#include <cstdint>

// Bytes written since the SD card driver last counted the used space.
// SDCardManager::sdUsedBytes() keeps its count for CACHE_MS, so it misses files written in that time.
class UsedSpaceTracker {
 public:
  static constexpr uint32_t CACHE_MS = 20000;  // SDCardManager::USED_BYTES_CACHE_TTL_MS

  // Call right before each SDCardManager::sdUsedBytes(): the first call, and any call CACHE_MS
  // after the last count, counts the card again. The driver reads the clock a moment later, so
  // forget the writes only once it has surely counted again (a double count only lowers free space).
  // A remount also makes the driver count again; the writes then count twice for up to CACHE_MS.
  void beforeQuery(const uint32_t nowMs) {
    if (counted && nowMs - countedAtMs <= CACHE_MS) return;
    counted = true;
    countedAtMs = nowMs;
    unseenBytes = 0;
  }
  void noteWritten(const uint64_t bytes) {
    if (counted) unseenBytes += bytes;  // otherwise the next query counts them
  }
  // Add to the driver's figure.
  uint64_t bytesNotCounted() const { return unseenBytes; }

 private:
  bool counted = false;
  uint32_t countedAtMs = 0;
  uint64_t unseenBytes = 0;
};
