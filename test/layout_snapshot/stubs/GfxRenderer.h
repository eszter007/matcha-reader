#pragma once

// The shared layout fixture with other metrics: glyphs have different widths, pairs kern, and each
// font size and face measures differently, so a width taken from the wrong glyph, font or style
// moves the words after it. Integer arithmetic only. Not the built-in fonts on purpose: the
// snapshots change when the layout does, not when a font is regenerated.
#define GfxRenderer FixedWidthRenderer
#include "../../chapter_html_slim_parser/stubs/GfxRenderer.h"
#undef GfxRenderer

#include "src/fontIds.h"

class GfxRenderer : public FixedWidthRenderer {
 public:
  uint16_t rubyScale_ = 128;
  uint16_t rubyScale() const { return rubyScale_; }

  static int emOf(const int font) {
    switch (font) {
      case NOTOSERIF_12_FONT_ID:
        return 25;
      case NOTOSERIF_14_FONT_ID:
        return 29;
      case NOTOSERIF_16_FONT_ID:
        return 33;
      case NOTOSERIF_18_FONT_ID:
        return 38;
      default:
        return 27;  // an SD-card or publisher font
    }
  }

  static int glyphAdvance(const int font, const uint32_t cp, const EpdFontFamily::Style style) {
    if (utf8IsCombiningMark(cp)) return 0;
    const int em = emOf(font);
    int width;
    if (utf8IsCjkCodepoint(cp) || utf8IsHangul(cp)) {
      width = em;
    } else {
      const bool lower = cp >= 'a' && cp <= 'z';
      const uint32_t drawn = lower && EpdFontFamily::isSmallCaps(style) ? cp - 'a' + 'A' : cp;
      width = em * static_cast<int>(20 + drawn * 7 % 29 + (drawn >= 'A' && drawn <= 'Z' ? 8 : 0)) / 64;
      if (style & EpdFontFamily::BOLD) width += 2;
      if (style & EpdFontFamily::ITALIC) width -= 1;
      if (drawn != cp) width = width * 3 / 4;
    }
    return EpdFontFamily::isSupSub(style) ? width / 2 : width;
  }

  static int pairKerning(const int font, const uint32_t left, const uint32_t right, const EpdFontFamily::Style style) {
    if (left == 0 || right == 0 || utf8IsCjkCodepoint(left) || utf8IsCjkCodepoint(right)) return 0;
    const uint32_t key = (left * 5 + right * 3 + emOf(font) + (style & EpdFontFamily::BOLD_ITALIC)) % 16;
    return key == 0 ? -2 : key == 1 ? -1 : key == 2 ? 1 : 0;
  }

  int getKerning(const int font, const uint32_t left, const uint32_t right, const EpdFontFamily::Style style,
                 const int8_t tracking = 0) const {
    return pairKerning(font, left, right, style) + trackingBetween(left, right, tracking);
  }
  int getSpaceWidth(const int font, EpdFontFamily::Style, int8_t = 0) const { return emOf(font) / 4; }
  int getSpaceAdvance(const int font, const uint32_t left, const uint32_t right, const EpdFontFamily::Style style,
                      const int8_t tracking = 0) const {
    return emOf(font) / 4 + pairKerning(font, left, ' ', style) + pairKerning(font, ' ', right, style) + tracking;
  }
  int getTextAdvanceX(const int font, const char* text, const EpdFontFamily::Style style,
                      const int8_t tracking = 0) const {
    int width = 0;
    uint32_t previous = 0;
    const auto* p = reinterpret_cast<const unsigned char*>(text);
    while (*p != '\0') {
      const uint32_t cp = utf8NextCodepoint(&p);
      if (previous != 0) width += getKerning(font, previous, cp, style, tracking);
      width += glyphAdvance(font, cp, style);
      previous = cp;
    }
    return width;
  }
  int getTextAdvanceX(const int font, const LaidOutText& text, const EpdFontFamily::Style style,
                      const int8_t tracking = 0, BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode = TextMeasureMode::Layout) const {
    return getTextAdvanceX(font, text.display ? text.display : text.text, style, tracking);
  }
  int getTextWidth(const int font, const char* text, const EpdFontFamily::Style style,
                   BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO) const {
    return getTextAdvanceX(font, text, style);
  }
  int getTextWidthScaled(const int font, const char* text, const uint16_t scale,
                         const EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                         BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO, const int8_t tracking = 0) const {
    return getTextAdvanceX(font, text, style, tracking) * scale / 256;
  }

  int getLineHeight(const int font) const { return emOf(font) * 4 / 3; }
  int getLineHeight(const int font, const float compression) const {
    return static_cast<int>(static_cast<float>(getLineHeight(font)) * compression + 0.5f);
  }
  int getLineHeightScaled(const int font, const uint16_t scale) const {
    return std::max(1, (getLineHeight(font) * scale + 128) / 256);
  }
  int getFontAscenderSize(const int font) const { return emOf(font) * 15 / 16; }
  int getFontInkHeight(const int font) const { return emOf(font) * 5 / 4; }
  bool getGlyphMetrics(const int font, const uint32_t cp, const EpdFontFamily::Style style, int* left, int* width,
                       int* top, int* height) const {
    const int advance = glyphAdvance(font, cp, style);
    if (left) *left = 1;
    if (width) *width = std::max(1, advance - 2);
    if (top) *top = emOf(font) * 11 / 16;
    if (height) *height = emOf(font) * 11 / 16;
    return advance > 0;
  }

  bool measuresFromSdTable(const int font) const { return emOf(font) == 27; }
  // Stands in for shaping: an Indic word is drawn in the form layout measured. A word with a danda
  // gets a wider form, one with a double danda a narrower one, and one with a ZWNJ none. The 12 pt
  // font has no forms at all.
  bool resolveForDisplay(const int font, const char* text, EpdFontFamily::Style, std::string& out) const {
    const std::string word(text);
    if (font == NOTOSERIF_12_FONT_ID || word.find("\u200C") != std::string::npos) return false;
    out = word;
    if (word.find("\u0964") != std::string::npos) out = "<" + word + ">";
    if (word.find("\u0965") != std::string::npos) out = "-";
    return true;
  }
};
