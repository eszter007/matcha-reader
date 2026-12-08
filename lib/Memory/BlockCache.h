#pragma once

#include <cstddef>
#include <cstdint>

class HalFile;

// Fixed-size blocks of dictionary files kept in PSRAM across lookups and pages, so words that
// come up again (する, こと, "the") are read from memory, not the card. Direct-mapped: a block
// that collides replaces the older one. Without PSRAM read() goes straight to the file.
// Single task only, like ResidentFiles: the reader and its lookup screens.
namespace BlockCache {

// Identifies one version of one file. `version` is the caller's staleness key (size, counts), so a
// replaced dictionary never serves old blocks.
uint32_t keyFor(const char* path, uint32_t version);

// Whether blocks are cached (PSRAM present and the pool allocated). Callers keep their own read
// path otherwise.
bool ready();

// Forgets every block. Call when dictionary files may have been replaced (uploads, downloads).
void clear();

// Copies `len` bytes at `offset` of `file` (`fileSize` bytes long) into `out`. False on a short
// read or a range past the end.
bool read(uint32_t key, HalFile& file, size_t fileSize, size_t offset, void* out, size_t len);

#ifdef BOARD_HAS_PSRAM
// The cached bytes from `offset` to the end of its block (`avail` of them), loading the block on a
// miss. Null on a read error, past the end, or when PSRAM is unavailable.
const uint8_t* view(uint32_t key, HalFile& file, size_t fileSize, size_t offset, size_t& avail);
#endif

}  // namespace BlockCache
