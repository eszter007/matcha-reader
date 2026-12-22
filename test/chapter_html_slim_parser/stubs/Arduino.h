#pragma once

#include <cstdint>

struct EspHostStub {
  uint32_t getFreeHeap() const { return UINT32_MAX; }
  uint32_t maxAllocHeap = UINT32_MAX;
  uint32_t getMaxAllocHeap() const { return maxAllocHeap; }
};

inline EspHostStub ESP;
inline void vTaskDelay(uint32_t) {}
// The clock stands still, or moves on by this much each time it is read.
inline uint32_t hostMillisStep = 0;
inline uint32_t millis() {
  static uint32_t now = 0;
  return now += hostMillisStep;
}
inline void delay(uint32_t) {}
