#pragma once

#include <cstddef>

inline unsigned long millis() { return 0; }

struct FakeEsp {
  size_t freeHeap = 1000000;
  size_t maxAlloc = 1000000;
  size_t getFreeHeap() const { return freeHeap; }
  size_t getMaxAllocHeap() const { return maxAlloc; }
};
inline FakeEsp ESP;
