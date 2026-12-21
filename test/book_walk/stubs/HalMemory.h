#pragma once

#include <cstddef>

struct HalMemory {
  struct Heap {
    size_t freeBytes;
    size_t largestBlockBytes;
  };
  static Heap getDefaultHeap() { return {200000, 100000}; }
  static size_t largestBlockFor(size_t) { return 100000; }
  static size_t freeBytesFor(size_t) { return 200000; }
};
