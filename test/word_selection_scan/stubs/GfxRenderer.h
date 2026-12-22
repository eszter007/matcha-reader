#pragma once

#include "FontCacheManager.h"

// The parser fixture's metrics, without a font cache.
#define GfxRenderer ParserFixtureRenderer
#include "../../chapter_html_slim_parser/stubs/GfxRenderer.h"
#undef GfxRenderer

class GfxRenderer : public ParserFixtureRenderer {
 public:
  int getRenderAdvanceX(int, const char*, EpdFontFamily::Style) const { return 8; }
  FontCacheManager* getFontCacheManager() const { return nullptr; }
};
