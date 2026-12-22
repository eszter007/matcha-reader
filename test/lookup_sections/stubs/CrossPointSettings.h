#pragma once

#include <cstdint>

struct CrossPointSettings {
  enum { WORD_LOOKUP_FONT_TINY, WORD_LOOKUP_FONT_SMALL, WORD_LOOKUP_FONT_MEDIUM, WORD_LOOKUP_FONT_LARGE };
  uint8_t wordLookupFontSize = WORD_LOOKUP_FONT_SMALL;
  static CrossPointSettings& getInstance() {
    static CrossPointSettings settings;
    return settings;
  }
};

#define SETTINGS CrossPointSettings::getInstance()
