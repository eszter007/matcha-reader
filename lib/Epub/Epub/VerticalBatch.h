#pragma once

#include <Arduino.h>
#include <HalMemory.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

// How much of a paragraph the vertical layout sees at once, and where its buffers come from.
namespace vertical_batch {

// The layout cannot see past one streamed batch (a word or a bracket split across the boundary
// is set without its other half). Boards with PSRAM stream 4x more text per batch: the text and
// stream buffers grow past 4 KB and are placed in PSRAM. The run count is not scaled: each run's
// strings are small blocks that stay in internal heap. 4x keeps a batch at half of the 16 KB
// paragraph limit, which would otherwise cut long paragraphs into columns.
#ifdef BOARD_HAS_PSRAM
inline constexpr size_t kScale = 4;
#else
inline constexpr size_t kScale = 1;
#endif

inline uint32_t largestBlockFor(const size_t bytes) { return static_cast<uint32_t>(HalMemory::largestBlockFor(bytes)); }

// Whether malloc can serve `bytes` and leave `margin` behind. It takes a small block from internal RAM first and from
// PSRAM when internal RAM has none, so there the largest block of either counts.
inline bool fitsHeap(const size_t bytes, const size_t margin) {
  if (HalMemory::largestBlockFor(bytes) >= bytes + margin) return true;
  return HalMemory::hasPsram() && HalMemory::getDefaultHeap().largestBlockBytes >= bytes + margin;
}

}  // namespace vertical_batch
