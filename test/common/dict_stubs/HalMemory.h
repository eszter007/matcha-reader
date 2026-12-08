#pragma once
#include <cstddef>

// Host stub: the heap-fit checks always pass.
class HalMemory {
 public:
  static size_t largestBlockFor(size_t) { return 1u << 30; }
  static size_t freeBytesFor(size_t) { return 1u << 30; }
};
