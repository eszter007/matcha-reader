#pragma once

#include <algorithm>
#include <cstdint>

#include "FakeHeap.h"

struct EspHostStub {
  uint32_t getMaxAllocHeap() const { return static_cast<uint32_t>(std::min<size_t>(fakeheap::left(), UINT32_MAX)); }
  uint32_t getFreeHeap() const { return getMaxAllocHeap(); }
};
inline EspHostStub ESP;
