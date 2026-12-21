#pragma once

#include <cstdint>

struct EspHostStub {
  uint32_t getFreeHeap() const { return UINT32_MAX; }
  uint32_t maxAllocHeap = UINT32_MAX;
  uint32_t getMaxAllocHeap() const { return maxAllocHeap; }
};

inline EspHostStub ESP;
inline void vTaskDelay(uint32_t) {}
inline uint32_t millis() { return 0; }
inline void delay(uint32_t) {}
