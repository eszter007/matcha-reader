#include "CoverCache.h"

#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <algorithm>
#include <functional>

namespace CoverCache {
namespace {

// 2 MB holds a few hundred grid thumbnails (a 160x240 1-bit cover is about 5 KB).
constexpr size_t ARENA_BYTES = 2 * 1024 * 1024;
constexpr size_t MAX_ENTRIES = 768;
// Larger files are not cover thumbnails; they keep the normal file path.
constexpr size_t MAX_FILE_BYTES = 64 * 1024;

struct Entry {
  uint32_t pathHash;  // 0 = free or invalidated
  uint32_t offset;
  uint32_t size;
};

HalMemory::PsramBuffer arena;
Entry* entries = nullptr;  // at the start of the arena
size_t entryCount = 0;
size_t used = 0;  // bytes of file data after the entry table
bool unavailable = false;

constexpr size_t TABLE_BYTES = MAX_ENTRIES * sizeof(Entry);

uint32_t hashOf(const std::string& path) {
  const auto h = static_cast<uint32_t>(std::hash<std::string>{}(path));
  return h ? h : 1;
}

bool ensureArena() {
  if (arena) return true;
  if (unavailable || !HalMemory::hasPsram()) return false;
  // Leave most of PSRAM to the reader: page snapshots, gray planes and font blocks live there too.
  if (HalMemory::getPsramHeap().freeBytes < 3 * ARENA_BYTES) {
    unavailable = true;
    LOG_DBG("CVC", "Not enough PSRAM for the cover cache");
    return false;
  }
  arena = HalMemory::allocatePsram(ARENA_BYTES);
  if (!arena) {
    unavailable = true;
    LOG_ERR("CVC", "PSRAM cover cache allocation failed (%u bytes)", unsigned(ARENA_BYTES));
    return false;
  }
  entries = reinterpret_cast<Entry*>(arena.get());
  entryCount = 0;
  used = 0;
  return true;
}

Entry* find(const uint32_t hash) {
  for (size_t i = 0; i < entryCount; i++) {
    if (entries[i].pathHash == hash) return &entries[i];
  }
  return nullptr;
}

SemaphoreHandle_t cacheLock() {
  static SemaphoreHandle_t lock = xSemaphoreCreateMutex();
  return lock;
}

// get() runs on the render task, warm() on the loop task and invalidate() on the cover worker.
struct Guard {
  Guard() {
    if (cacheLock()) xSemaphoreTake(cacheLock(), portMAX_DELAY);
  }
  ~Guard() {
    if (cacheLock()) xSemaphoreGive(cacheLock());
  }
};

const uint8_t* load(const std::string& path, const uint32_t hash, size_t& size, const bool mayReset) {
  if (const Entry* e = find(hash)) {
    size = e->size;
    return arena.get() + TABLE_BYTES + e->offset;
  }
  HalFile file;
  if (!Storage.openFileForRead("CVC", path, file)) return nullptr;
  const size_t fileSize = file.size();
  if (fileSize == 0 || fileSize > MAX_FILE_BYTES) return nullptr;
  if (entryCount == MAX_ENTRIES || used + fileSize > ARENA_BYTES - TABLE_BYTES) {
    if (!mayReset) return nullptr;
    // Full: start over. Covers on screen are reloaded on their next draw.
    LOG_DBG("CVC", "Cover cache full (%u entries, %u bytes); resetting", unsigned(entryCount), unsigned(used));
    entryCount = 0;
    used = 0;
  }
  uint8_t* dst = arena.get() + TABLE_BYTES + used;
  if (file.read(dst, fileSize) != static_cast<int>(fileSize)) return nullptr;
  entries[entryCount++] = Entry{hash, static_cast<uint32_t>(used), static_cast<uint32_t>(fileSize)};
  used += (fileSize + 3) & ~size_t{3};
  size = fileSize;
  return dst;
}

}  // namespace

const uint8_t* get(const std::string& path, size_t& size) {
  Guard guard;
  if (path.empty() || !ensureArena()) return nullptr;
  return load(path, hashOf(path), size, /*mayReset=*/true);
}

void warm(const std::string& path) {
  Guard guard;
  if (path.empty() || !ensureArena()) return;
  size_t size = 0;
  // Never resets: the render task may be drawing from the arena right now.
  load(path, hashOf(path), size, /*mayReset=*/false);
}

void invalidate(const std::string& path) {
  Guard guard;
  if (!arena) return;
  if (Entry* e = find(hashOf(path))) e->pathHash = 0;
}

}  // namespace CoverCache
