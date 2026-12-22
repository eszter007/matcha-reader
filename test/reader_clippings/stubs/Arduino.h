#pragma once

#include <cstdint>

inline unsigned long fakeMillis = 0;
inline unsigned long millis() { return fakeMillis; }
inline void vTaskDelay(uint32_t) {}

struct FakeEsp {
  uint32_t freeHeap = UINT32_MAX;
  uint32_t maxAlloc = UINT32_MAX;
  uint32_t getFreeHeap() const { return freeHeap; }
  uint32_t getMaxAllocHeap() const { return maxAlloc; }
};
inline FakeEsp ESP;
