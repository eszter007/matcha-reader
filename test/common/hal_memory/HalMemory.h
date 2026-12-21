#pragma once

// Host stand-in for lib/hal/HalMemory.h. Kept alone in its folder: a test that links the real
// HalMemory must not find this header through a shared stubs folder.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

namespace fake {
// What largestBlockFor() and freeBytesFor() report.
inline size_t largestBlock = size_t{1} << 30;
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
  static size_t largestBlockFor(size_t) {
    int& left = fake::heapChecksUntilLow;
    return left >= 0 && left-- == 0 ? 0 : fake::largestBlock;
  }
  static size_t freeBytesFor(size_t) { return fake::largestBlock; }
};
