#pragma once

#include <cstdint>
#include <cstdlib>

#include "FakeReader.h"

inline unsigned long millis() { return fake.now; }
struct FakeEsp {
  uint32_t getFreeHeap() const { return fake.freeHeap; }
  uint32_t getMaxAllocHeap() const { return fake.maxAlloc; }
};
inline FakeEsp ESP;
