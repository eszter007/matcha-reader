#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct VerticalGlyph {
  uint32_t codepoint = 0;
  uint8_t style = 0;
};
struct VerticalParsedText {
  static bool isImageMarker(const uint32_t codepoint) { return codepoint == 0xFFFC; }
};

struct VerticalPage {
  std::vector<VerticalGlyph> glyphs{1};
  std::string text;  // of every image marker: path, source, width and height
  bool imageRotated = false;
  std::string imagePath;  // set on an image page
  std::string imageSrcPath;
  int16_t imageWidth = 1;
  int16_t imageHeight = 1;
  bool isImagePage() const { return !imagePath.empty(); }
  const std::string& glyphTextStr(const VerticalGlyph&) const { return text; }
};
