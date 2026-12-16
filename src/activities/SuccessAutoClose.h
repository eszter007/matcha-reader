#pragma once

#include <Arduino.h>

// Success screens after a download, install or sync close by themselves after this long.
inline constexpr unsigned long SUCCESS_AUTO_CLOSE_MS = 2000;

// shownAt is millis() when the success screen appeared, 0 while none is shown.
inline bool successScreenExpired(const unsigned long shownAt) {
  return shownAt != 0 && millis() - shownAt >= SUCCESS_AUTO_CLOSE_MS;
}
