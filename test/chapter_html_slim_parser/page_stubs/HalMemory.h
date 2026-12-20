#pragma once

// For the targets that compile Page.cpp. Kept out of ../stubs, which other tests share with the real HalMemory.

#include <cstddef>
#include <cstdint>

namespace HalMemoryTest {
inline int checksUntilLow = -1;  // -1: never
}  // namespace HalMemoryTest

struct HalMemory {
  static size_t largestBlockFor(size_t) {
    int& left = HalMemoryTest::checksUntilLow;
    return left >= 0 && left-- == 0 ? 0 : SIZE_MAX;
  }
};
