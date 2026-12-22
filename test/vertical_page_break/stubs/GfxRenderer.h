#pragma once
#include <EpdFontFamily.h>
#include <Utf8.h>

#include <cstddef>
#include <cstdint>
#include <string>
namespace BidiUtils {
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
}
// Fixture: a 20px em; every glyph's ink fills 16px centred in its cell.
class GfxRenderer {
 public:
  static constexpr int EM = 20;
  static inline int latinAdvance = EM;  // of an ASCII character
  void ensureSdCardFontReady(int, const char*, uint8_t = 0x0F) const {}
  void ensureSdCardFontReady(int, const char* const*, const size_t*, size_t, uint8_t = 0x0F) const {}
  int getTextAdvanceX(int, const char* text, EpdFontFamily::Style, int8_t = 0) const { return width(text); }
  int getRenderAdvanceX(int, const char* text, EpdFontFamily::Style) const { return width(text); }
  static constexpr int HIGH_INK_FONT = 77;  // a font whose ink starts 2px higher
  bool getGlyphMetrics(int fontId, uint32_t, EpdFontFamily::Style, int* left, int* width, int* top, int* height) const {
    *left = 2;
    *width = 16;
    *top = fontId == HIGH_INK_FONT ? 18 : 16;
    *height = 16;
    return true;
  }
  int getFontAscenderSize(int) const { return 16; }
  bool ownFaceHasCodepoint(int, uint32_t, EpdFontFamily::Style = EpdFontFamily::REGULAR) const { return true; }
  int getLineHeight(int) const { return EM; }
  int getLineHeight(int, float c) const { return static_cast<int>(EM * c); }
  bool verticalPunctInkBox(int, uint32_t, EpdFontFamily::Style, int cellTopY, int cellSize, int, int* inkTop,
                           int* inkHeight, uint16_t scale = 256) const {
    *inkTop = cellTopY + 2 * scale / 256;
    *inkHeight = cellSize * 16 / 20;
    return true;
  }

 private:
  static int width(const char* s) {
    int px = 0;
    for (; *s; s++)
      if ((*s & 0xC0) != 0x80) px += (*s & 0x80) == 0 ? latinAdvance : EM;
    return px;
  }
};
