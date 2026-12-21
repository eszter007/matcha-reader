#pragma once
#include <cstddef>

namespace fake {
inline size_t syncHeap = 68000;
inline bool syncBufferAllocated = false;
}  // namespace fake
struct HalMemory {
  struct Heap {
    size_t freeBytes;
    size_t largestBlockBytes;
  };
  static Heap getDefaultHeap() {
    const size_t available = fake::syncHeap - (fake::syncBufferAllocated ? 16384 : 0);
    return {available, available};
  }
  static size_t largestBlockFor(size_t) { return getDefaultHeap().largestBlockBytes; }
  static size_t freeBytesFor(size_t) { return getDefaultHeap().freeBytes; }
};
