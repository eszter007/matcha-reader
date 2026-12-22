#pragma once

#include <cstddef>

// A heap of limited size behind the test's operator new. Plain new restarts the device when it fails: here it succeeds
// and sets `restarted`.
namespace fakeheap {
inline size_t used = 0;
inline size_t limit = static_cast<size_t>(-1);
inline bool restarted = false;
inline size_t left() { return used < limit ? limit - used : 0; }
}  // namespace fakeheap
