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
  void fillRectDither(int x, int y, int width, int height, Color) const { fills.push_back({x, y, width, height}); }
  void drawPixel(int, int, bool = true) const { ++pixels; }
};
