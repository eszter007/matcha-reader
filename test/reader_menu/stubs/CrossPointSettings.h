#pragma once

#include <cstdint>

// The limits ReaderPanelControls.h reads; the real header needs the firmware libraries.
struct CrossPointSettings {
  enum { ORIENTATION_COUNT = 4 };
  enum {
    LINE_SPACING_100 = 0,
    LINE_SPACING_120 = 2,
    LINE_SPACING_145 = 4,
    LINE_SPACING_175 = 6,
    LINE_COMPRESSION_COUNT = 7
  };
  static constexpr uint8_t SCREEN_MARGIN_MIN = 5;
  static constexpr uint8_t SCREEN_MARGIN_MAX = 40;
  static constexpr uint8_t SCREEN_MARGIN_STEP = 5;
};
