#pragma once

#include <EpdFontFamily.h>
#include <Utf8.h>

#include <deque>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace BidiUtils {
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
}

enum Color : uint8_t { Clear = 0x00, White = 0x01, LightGray = 0x05, DarkGray = 0x0A, Black = 0x10 };

class GfxRenderer {
 public:
  enum class TextMeasureMode { Layout, Rendered };
  struct LaidOutText {
    const char* text;
    const char* display;
  };
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  RenderMode renderMode = BW;
  bool absoluteGrayPlanes = false;
  RenderMode getRenderMode() const { return renderMode; }
  bool grayPlanesAreAbsolute() const { return absoluteGrayPlanes; }
  // The fixture has no framebuffer to lend; image probes run as without a loan.
  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer&) {}
    void end() {}
  };
  // Ruby size hooks (lib/Epub/Epub/RubyText.h): bitmap faces drawn as is, ruby at half size.
  struct FaceScale {
    bool identity() const { return true; }
  };
  bool isVectorFont(int) const { return false; }
  // Whether the font draws Greek letters; every other codepoint is covered.
  bool greekFont = true;
  bool ownFaceHasCodepoint(int, uint32_t cp, EpdFontFamily::Style = EpdFontFamily::REGULAR) const {
    return greekFont || cp < 0x370 || cp > 0x3FF;
  }
  FaceScale faceScaleFor(int) const { return {}; }
  uint16_t rubyScale() const { return 128; }
  // Fixture metrics: every glyph is 8 px wide, a space is 4 px, kerning is zero.
  static int trackingBetween(uint32_t left, uint32_t right, int8_t tracking) {
    return left == 0 || left == ' ' || right == ' ' ? 0 : tracking;
  }
  // Active gray strip band as a logical rectangle [x0, x1) x [y0, y1). Unset, it matches
  // everything, as the real renderer does outside strip mode.
  struct StripBand {
    int x0, y0, x1, y1;
  };
  std::optional<StripBand> strip;
  bool glyphIntersectsStrip(int x0, int y0, int x1, int y1) const {
    return !strip || !(x1 < strip->x0 || x0 >= strip->x1 || y1 < strip->y0 || y0 >= strip->y1);
  }
  bool isFontCacheScanning() const { return false; }
  void drawLine(int, int, int, int, int, bool) const {}
  // Filled panel backgrounds (PageBox with filled=true); drawing is not what these tests assert.
  void fillRect(int, int, int, int, bool) const {}
  void fillRectDither(int, int, int, int, Color) const {}
  // Signatures mirror the real renderer, trailing defaults included: TextBlock::render() calls
  // these with and without letterSpacing, and the scaled variants carry the fork's per-word
  // scaling (ruby and mixed-size runs).
  // Bold glyphs can be wider than regular ones; the focus-reading test sets this.
  int boldGlyphAdvance = 8;
  struct TextDraw {
    int x;
    std::string text;
    EpdFontFamily::Style style;
    BidiUtils::BidiBaseDir direction;
  };
  // Every string drawText received, in order (a laid-out word's display form when it has one).
  mutable std::vector<TextDraw> textDraws;
  void drawText(int, int x, int, const char* text, bool = true, EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir direction = BidiUtils::BidiBaseDir::AUTO, int8_t = 0) const {
    textDraws.push_back({x, text, style, direction});
  }
  void drawTextScaled(int font, int x, int y, const char* text, uint16_t, bool black = true,
                      EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                      BidiUtils::BidiBaseDir direction = BidiUtils::BidiBaseDir::AUTO, int8_t spacing = 0) const {
    drawText(font, x, y, text, black, style, direction, spacing);
  }
  void drawText(int font, int x, int y, const LaidOutText& text, bool black, EpdFontFamily::Style style,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const {
    drawText(font, x, y, text.display ? text.display : text.text, black, style, baseDir, tracking);
  }
  int getTextWidth(int font, const char* text, EpdFontFamily::Style style,
                   BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO) const {
    return getTextAdvanceX(font, text, style);
  }
  int getTextWidthScaled(int font, const char* text, uint16_t scale,
                         EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                         BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO, int8_t = 0) const {
    return getTextAdvanceX(font, text, style) * scale / 256;
  }
  int getScreenWidth() const { return 480; }
  int getScreenHeight() const { return 800; }
  // Mirrors the real renderer: the line-spacing factor scales the leading.
  int getLineHeight(int, const float compression = 1.0f) const { return static_cast<int>(16 * compression + 0.5f); }
  // 8.8 fixed-point magnification of the leading, for lines carrying a word-scale tag.
  int getLineHeightScaled(const int font, const uint16_t scale) const {
    const int natural = getLineHeight(font);
    if (scale == 256) return natural;
    const int scaled = (natural * scale + 128) / 256;
    return scaled > 1 ? scaled : 1;
  }
  int getFontAscenderSize(int) const { return 12; }
  // Ascender + descender. Deliberately exceeds the 16px advance getLineHeight reports, mirroring
  // the built-in faces whose advanceY is smaller than their own ink.
  int getFontInkHeight(int) const { return 18; }
  int getSpaceWidth(int, EpdFontFamily::Style, int8_t = 0) const { return 4; }
  int getTextAdvanceX(int, const char* text, EpdFontFamily::Style style, int8_t = 0) const {
    // Per CHARACTER, not per byte: the real renderer advances once per glyph, so counting bytes
    // would measure any non-ASCII text (an em dash, a guillemet) two or three times too wide.
    int width = 0;
    for (const char* p = text; *p != '\0'; ++p) {
      if ((static_cast<unsigned char>(*p) & 0xC0) != 0x80) {  // skip continuation bytes
        width += (style & EpdFontFamily::BOLD) ? boldGlyphAdvance : 8;
      }
    }
    return width;
  }
  int getTextAdvanceX(int font, const LaidOutText& text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const {
    (void)baseDir;
    (void)mode;
    return getTextAdvanceX(font, text.display ? text.display : text.text, style, tracking);
  }
  // The delta the real renderer reports between two glyphs. The stub has no kerning pairs, so
  // tracking (CSS letter-spacing plus the reader's character-spacing setting, which callers
  // combine into this one value) is the whole of it -- returning 0 regardless left every
  // spacing test measuring untracked text.
  int getKerning(int, uint32_t, uint32_t, EpdFontFamily::Style, const int8_t letterSpacing = 0) const {
    return letterSpacing;
  }
  int getSpaceAdvance(int, uint32_t, uint32_t, EpdFontFamily::Style, int8_t = 0) const { return 4; }
  bool measuresFromSdTable(int) const { return false; }
  void ensureSdCardFontReady(int, const char*, uint8_t = 0x0F) const {}
  // Packed variant: ParsedText hands the layout path whole WordStore chunks rather than
  // per-word strings, so the stub has to accept that shape too.
  void ensureSdCardFontReady(int, const char* const*, const size_t*, size_t, bool, bool, uint8_t = 0x0F) const {}
  // Square 8x8 ink box with a 1px left bearing, sitting on the baseline. Matches the 8px
  // advance getTextAdvanceX reports per character, so a drop cap's reserved column and the
  // words measured beside it stay consistent in the tests.
  bool getGlyphMetrics(int, uint32_t, EpdFontFamily::Style, int* left, int* width, int* top, int* height) const {
    if (left) *left = 1;
    if (width) *width = 8;
    if (top) *top = 8;
    if (height) *height = 8;
    return true;
  }
  bool drawCharUpscaled(int, uint32_t, int, int, int, bool = true, EpdFontFamily::Style = EpdFontFamily::REGULAR,
                        int* = nullptr, int* = nullptr) const {
    return true;
  }

  bool resolveForDisplay(int, const char*, EpdFontFamily::Style, std::string&) const { return false; }
  inline static unsigned shapingMemoStarts = 0;
  struct ShapingMemoScope {
    explicit ShapingMemoScope(bool enabled = true) {
      if (enabled) ++shapingMemoStarts;
    }
    ~ShapingMemoScope() {}
  };
};
