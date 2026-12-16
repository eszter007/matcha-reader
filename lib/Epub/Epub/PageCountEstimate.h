#pragma once

#include <cstdint>

// A chapter's total page count while it is still being laid out: the pages built so far scaled by
// the share of the chapter's HTML parsed, damped by an exponential moving average. The raw ratio
// jitters as the build crosses dense and sparse parts of the chapter. Shared by the horizontal and
// vertical layouts.
struct PageCountEstimate {
  // `built` pages came from `consumed` of `total` HTML bytes. Never returns less than `floor`, the
  // pages already available. Returns `floor` until there is something to extrapolate from.
  uint16_t update(const uint32_t built, const uint32_t consumed, const uint32_t total, const uint16_t floor) {
    if (built == 0 || consumed == 0 || total <= consumed) return floor;
    const uint64_t raw = static_cast<uint64_t>(built) * total / consumed;
    // Stepped once per build advance, not per redraw, so the rate does not depend on repaints.
    constexpr float ALPHA = 0.25f;  // weight of each new sample; lower = steadier but slower to settle
    if (smoothed <= 0) {
      smoothed = static_cast<float>(raw);
    } else if (consumed != smoothedAt) {
      smoothed += ALPHA * (static_cast<float>(raw) - smoothed);
    }
    smoothedAt = consumed;
    const uint64_t est = static_cast<uint64_t>(smoothed + 0.5f);
    if (est <= floor) return floor;
    return est > 60000 ? 60000 : static_cast<uint16_t>(est);
  }

 private:
  float smoothed = 0;  // 0: not seeded yet
  uint32_t smoothedAt = 0;
};
