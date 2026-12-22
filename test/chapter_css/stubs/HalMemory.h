#pragma once

#include <cstddef>

#include "FakeHeap.h"

class HalMemory {
 public:
  struct HeapStats {
    size_t freeBytes;
    size_t largestBlockBytes;
  };
  static HeapStats getDefaultHeap() { return {fakeheap::left(), fakeheap::left()}; }
};
