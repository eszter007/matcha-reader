#pragma once

#include <string>

namespace syncedPosition {
struct Position {
  std::string progress;
  float percentage = 0;
};
inline bool offered = false;
inline Position position;
inline bool load(const std::string&, Position& out) {
  if (offered) out = position;
  return offered;
}
inline void dismiss(const std::string&) { offered = false; }
}  // namespace syncedPosition
