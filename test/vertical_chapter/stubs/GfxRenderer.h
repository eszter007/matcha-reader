#pragma once

// The parser test's renderer with the metrics of the vertical layout test: a 20px em, every glyph's
// ink 16px, centred in its cell.
#define GfxRenderer FixedWidthRenderer
#include "../../chapter_html_slim_parser/stubs/GfxRenderer.h"
#undef GfxRenderer

#include <algorithm>
#include <string_view>

class FontCacheManager;

class GfxRenderer : public FixedWidthRenderer {
 public:
  static constexpr int EM = 20;
  struct FrameBufferLoan {
    explicit FrameBufferLoan(GfxRenderer&) {}
  };
  bool hasFrameBuffer() const { return false; }
  FontCacheManager* getFontCacheManager() const { return nullptr; }
  void getOrientedViewableTRBL(int* top, int* right, int* bottom, int* left) const {
    *top = *right = *bottom = *left = 0;
  }
  void ensureSdCardFontReady(int, const char*, uint8_t = 0x0F) const {}
  int getTextAdvanceX(int, const char* text, EpdFontFamily::Style, int8_t = 0) const {
    const std::string_view s(text);
    return EM * static_cast<int>(std::count_if(s.begin(), s.end(), [](const char c) { return (c & 0xC0) != 0x80; }));
  }
  int getRenderAdvanceX(int font, const char* text, EpdFontFamily::Style style) const {
    return getTextAdvanceX(font, text, style);
  }
  bool getGlyphMetrics(int, uint32_t, EpdFontFamily::Style, int* left, int* width, int* top, int* height) const {
    *left = 2;
    *width = *top = *height = 16;
    return true;
  }
  int getFontAscenderSize(int) const { return 16; }
  int getLineHeight(int) const { return EM; }
  int getLineHeight(int, float compression) const { return static_cast<int>(EM * compression); }
  bool verticalPunctInkBox(int, uint32_t, EpdFontFamily::Style, int cellTopY, int cellSize, int, int* inkTop,
                           int* inkHeight, uint16_t scale = 256) const {
    *inkTop = cellTopY + 2 * scale / 256;
    *inkHeight = cellSize * 16 / 20;
    return true;
  }
};
