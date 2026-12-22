#pragma once

#include <HalMemory.h>

#include <cstddef>

// Whether malloc can serve `bytes` and leave `margin` behind. It takes a small block from internal RAM first and from
// PSRAM when internal RAM has none, so there the largest block of either counts.
inline bool fitsHeap(const size_t bytes, const size_t margin) {
  const auto fits = [&](const size_t largest) { return largest >= margin && bytes <= largest - margin; };
  return fits(HalMemory::largestBlockFor(bytes)) ||
         (HalMemory::hasPsram() && fits(HalMemory::getDefaultHeap().largestBlockBytes));
}
