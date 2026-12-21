#pragma once

#include <chrono>

// DictIndex gates large definition allocations on the ESP heap introspection API; the host heap
// is effectively unlimited, so report a block big enough that nothing is ever skipped.
struct EspStubClass {
  unsigned getMaxAllocHeap() const { return 0x7FFFFFFFu; }
  unsigned getFreeHeap() const { return 0x7FFFFFFFu; }
};
inline EspStubClass ESP;

inline unsigned long millis() {
  using namespace std::chrono;
  return static_cast<unsigned long>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
