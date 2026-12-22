#pragma once

#include "FakeReader.h"

struct FontDecompressor {
  uint32_t getStarvedGlyphCount() const { return fake.starvedGlyphs; }
};
