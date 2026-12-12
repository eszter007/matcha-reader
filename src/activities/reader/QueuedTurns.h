#pragma once

#include <algorithm>
#include <cstdint>

// Page-turn presses that arrive while the panel is busy are counted, up to four either way, and
// applied together once it is free.
constexpr int8_t kMaxQueuedTurns = 4;

constexpr int8_t queueTurn(const int8_t pending, const bool forward) {
  return static_cast<int8_t>(std::clamp(pending + (forward ? 1 : -1), -kMaxQueuedTurns, +kMaxQueuedTurns));
}
