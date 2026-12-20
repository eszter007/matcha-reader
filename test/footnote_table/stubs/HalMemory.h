#pragma once
#include <cstddef>

namespace fake {
inline size_t largestBlock = size_t{1} << 30;
}  // namespace fake

// Host stub: the largest free block is fake::largestBlock.
class HalMemory {
 public:
  static size_t largestBlockFor(size_t) { return fake::largestBlock; }
};
