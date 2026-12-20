#pragma once

#include <ctime>

class HalClock {
 public:
  bool set = false;
  struct tm now = {};
  bool localTime(struct tm& out) const {
    if (set) out = now;
    return set;
  }
};
inline HalClock halClock;
