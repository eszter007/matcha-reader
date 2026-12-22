#pragma once

// The fixture of the parser test, with what a section build asks of the renderer besides measuring.
#define GfxRenderer FixedWidthRenderer
#include "../../chapter_html_slim_parser/stubs/GfxRenderer.h"
#undef GfxRenderer

class FontCacheManager;

class GfxRenderer : public FixedWidthRenderer {
 public:
  uint16_t rubyScale_ = 128;
  uint16_t rubyScale() const { return rubyScale_; }
  void setRubyScale(const uint16_t scale) { rubyScale_ = scale; }
  struct FrameBufferLoan {
    explicit FrameBufferLoan(GfxRenderer&) {}
  };
  bool hasFrameBuffer() const { return false; }
  FontCacheManager* getFontCacheManager() const { return nullptr; }
};
