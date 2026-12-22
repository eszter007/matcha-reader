#pragma once

// Host stand-in for lib/hal/HalMemory.h. Kept alone in its folder: a test that links the real
// HalMemory must not find this header through a shared stubs folder.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

namespace fake {
// The largest free block of internal RAM.
inline size_t largestBlock = size_t{1} << 30;
// The largest free block of PSRAM. 0: a board without it.
inline size_t psramBlock = 0;
// Counts largestBlockFor() calls down: the call that finds it at 0 reports no memory. -1: never.
inline int heapChecksUntilLow = -1;
// allocatePsram() fails.
inline bool failPsram = false;
}  // namespace fake

class HalMemory {
 public:
  using PsramBuffer = std::unique_ptr<uint8_t[]>;
  static PsramBuffer allocatePsram(const size_t bytes) {
    return fake::failPsram ? nullptr : PsramBuffer(new (std::nothrow) uint8_t[bytes]);
  }
  // As the device: malloc asks PSRAM first only from this size on.
  static constexpr size_t PSRAM_FIRST_BYTES = 4096;
  static size_t largestBlockFor(const size_t bytes) {
    int& left = fake::heapChecksUntilLow;
    if (left >= 0 && left-- == 0) return 0;
    return bytes < PSRAM_FIRST_BYTES ? fake::largestBlock : getDefaultHeap().largestBlockBytes;
  }
  struct HeapStats {
    size_t freeBytes;
    size_t largestBlockBytes;
  };
  static HeapStats getDefaultHeap() {
    const size_t bytes = std::max(fake::largestBlock, fake::psramBlock);
    return {bytes, bytes};
  }
  static bool hasPsram() { return fake::psramBlock > 0; }
  static size_t freeBytesFor(size_t) { return fake::largestBlock; }
};
