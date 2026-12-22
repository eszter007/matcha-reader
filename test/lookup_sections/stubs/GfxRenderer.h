#pragma once

#include <EpdFontFamily.h>

#include <cstdint>
#include <map>

class Bitmap;
class FontCacheManager;

// Enough for DefinitionTextRenderer.cpp to link; the tests draw nothing.
class GfxRenderer {
 public:
  struct Font {
    const void* getData(EpdFontFamily::Style) const { return nullptr; }
  };
  std::map<int, Font> fonts;
  const std::map<int, Font>& getFontMap() const { return fonts; }
  FontCacheManager* getFontCacheManager() const { return nullptr; }
  int getTextWidthScaled(int, const char*, uint16_t, EpdFontFamily::Style = EpdFontFamily::REGULAR) const { return 0; }
  int getLineHeightScaled(int, uint16_t) const { return 0; }
  void drawTextScaled(int, int, int, const char*, uint16_t, bool, EpdFontFamily::Style = EpdFontFamily::REGULAR) const {
  }
  void drawLine(int, int, int, int, int, bool) const {}
  void drawBitmap(const Bitmap&, int, int, int, int, int, int, bool, bool, bool) const {}
  void prewarmText(int, const char*, uint8_t) const {}
};
