#include "BlockCache.h"

#include <HalStorage.h>

#include <algorithm>
#include <cstring>

#ifdef BOARD_HAS_PSRAM
#include <HalMemory.h>
#include <Logging.h>
#endif

namespace BlockCache {

uint32_t keyFor(const char* path, const uint32_t version) {
  uint32_t h = 2166136261u;  // FNV-1a
  for (const char* p = path; p && *p; ++p) h = (h ^ static_cast<uint8_t>(*p)) * 16777619u;
  h = (h ^ version) * 16777619u;
  return h ? h : 1;  // 0 marks an empty slot
}

#ifdef BOARD_HAS_PSRAM
namespace {
constexpr size_t BLOCK_BYTES = 4096;
// 1 MB of PSRAM, taken on the first lookup and kept. Measured on a Japanese page: cut the time
// on .idx card reads from 530-700 ms to 315-430 ms.
constexpr size_t SLOTS = 256;

struct Tag {
  uint32_t key;
  uint32_t block;
};

HalMemory::PsramBuffer g_data;
Tag* g_tags = nullptr;  // inside g_data, after the blocks
bool g_tried = false;

bool ensurePool() {
  if (g_data) return true;
  if (g_tried) return false;
  g_tried = true;
  g_data = HalMemory::allocatePsram(SLOTS * (BLOCK_BYTES + sizeof(Tag)));
  if (!g_data) {
    LOG_ERR("BLK", "No PSRAM for the dictionary block cache; reading the card");
    return false;
  }
  g_tags = reinterpret_cast<Tag*>(g_data.get() + SLOTS * BLOCK_BYTES);
  std::memset(g_tags, 0, SLOTS * sizeof(Tag));
  return true;
}

// The cached block `block` of the file, loaded on a miss. Null on a read error.
const uint8_t* blockFor(const uint32_t key, HalFile& file, const size_t fileSize, const uint32_t block) {
  const size_t slot = ((key * 2654435761u) ^ (block * 40503u)) % SLOTS;
  Tag& tag = g_tags[slot];
  uint8_t* data = g_data.get() + slot * BLOCK_BYTES;
  if (tag.key == key && tag.block == block) return data;
  const size_t start = static_cast<size_t>(block) * BLOCK_BYTES;
  const size_t n = std::min(BLOCK_BYTES, fileSize - start);
  tag.key = 0;  // invalid until the read completes
  if (!file.seek(start) || file.read(data, n) != static_cast<int>(n)) return nullptr;
  tag.key = key;
  tag.block = block;
  return data;
}
}  // namespace

bool ready() { return ensurePool(); }

void clear() {
  if (g_tags) std::memset(g_tags, 0, SLOTS * sizeof(Tag));
}

const uint8_t* view(const uint32_t key, HalFile& file, const size_t fileSize, const size_t offset, size_t& avail) {
  avail = 0;
  if (offset >= fileSize || !ensurePool()) return nullptr;
  const uint8_t* src = blockFor(key, file, fileSize, static_cast<uint32_t>(offset / BLOCK_BYTES));
  if (!src) return nullptr;
  const size_t at = offset % BLOCK_BYTES;
  avail = std::min(BLOCK_BYTES - at, fileSize - offset);
  return src + at;
}

bool read(const uint32_t key, HalFile& file, const size_t fileSize, size_t offset, void* out, size_t len) {
  if (offset > fileSize || len > fileSize - offset) return false;
  if (!ensurePool()) return file.seek(offset) && file.read(out, len) == static_cast<int>(len);
  auto* dst = static_cast<uint8_t*>(out);
  while (len > 0) {
    const uint32_t block = static_cast<uint32_t>(offset / BLOCK_BYTES);
    const uint8_t* src = blockFor(key, file, fileSize, block);
    if (!src) return false;
    const size_t at = offset % BLOCK_BYTES;
    const size_t n = std::min(len, BLOCK_BYTES - at);
    std::memcpy(dst, src + at, n);
    dst += n;
    offset += n;
    len -= n;
  }
  return true;
}
#else
bool ready() { return false; }

void clear() {}

bool read(uint32_t, HalFile& file, const size_t fileSize, const size_t offset, void* out, const size_t len) {
  if (offset > fileSize || len > fileSize - offset) return false;
  return file.seek(offset) && file.read(out, len) == static_cast<int>(len);
}
#endif

}  // namespace BlockCache
