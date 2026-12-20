#pragma once

#include <cstdint>

struct CrossPointSettings {
  uint8_t clockFormat = 0;  // 1 = 12-hour
};
inline CrossPointSettings testSettings;
#define SETTINGS testSettings
