#pragma once

// The parser fixture's metrics (8 px per character, 16 px lines), plus the fills a highlight draws.
#define GfxRenderer ParserFixtureRenderer
#include "../../chapter_html_slim_parser/stubs/GfxRenderer.h"
#undef GfxRenderer

class GfxRenderer : public ParserFixtureRenderer {
 public:
  struct Fill {
    int x, y, width, height;
    bool operator==(const Fill&) const = default;
  };
  mutable std::vector<Fill> fills;
  mutable int pixels = 0;
  // A face drawn larger than its glyphs were made. As in the real renderer, only plain text is
  // measured with it: a display form is measured as it is stored.
  int faceScale = 1;
  void (*onMeasure)() = nullptr;  // runs before each measured word, like another task would
  int getTextAdvanceX(int font, const char* text, EpdFontFamily::Style style, int8_t tracking = 0) const {
    if (onMeasure) onMeasure();
    const int width = ParserFixtureRenderer::getTextAdvanceX(font, text, style, tracking);
    const int gaps = width > 0 ? width / 8 - 1 : 0;  // the fixture's letters are 8 px wide
    return faceScale * width + gaps * tracking;
  }
  int getTextAdvanceX(int font, const LaidOutText& text, EpdFontFamily::Style style, int8_t tracking = 0) const {
    return ParserFixtureRenderer::getTextAdvanceX(font, text, style, tracking);
  }
  void fillRectDither(int x, int y, int width, int height, Color) const { fills.push_back({x, y, width, height}); }
  struct Line {
    int x1, y1, x2, y2;
    bool operator==(const Line&) const = default;
  };
  mutable std::vector<Line> lines;
  void drawLine(int x1, int y1, int x2, int y2, bool) const { lines.push_back({x1, y1, x2, y2}); }
  using ParserFixtureRenderer::drawLine;
  // Where a word was drawn, whichever way.
  struct Word {
    int x, y;
    bool black;
    int8_t tracking;
    bool operator==(const Word&) const = default;
  };
  mutable std::vector<Word> drawnWords;
  void drawText(int, int x, int y, const LaidOutText&, bool black, EpdFontFamily::Style, BidiUtils::BidiBaseDir,
                int8_t tracking) const {
    drawnWords.push_back({x, y, black, tracking});
  }
  void drawTextScaled(int, int x, int y, const char*, uint16_t, bool black, EpdFontFamily::Style,
                      BidiUtils::BidiBaseDir, int8_t tracking) const {
    drawnWords.push_back({x, y, black, tracking});
  }
  using ParserFixtureRenderer::drawText;
  void drawPixel(int, int, bool = true) const { ++pixels; }
};
