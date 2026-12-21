#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct VerticalGlyph {
  uint8_t style = 0;
};

struct VerticalPage {
  int index = 0;
  bool image = false;
  std::vector<VerticalGlyph> glyphs{1};
  bool isImagePage() const { return image; }
};
