#pragma once

// No test registers an SD font; the renderer only has to compile against one.

#include <EpdFont.h>

#include <cstddef>
#include <cstdint>

class SdCardFont {
 public:
  static SdCardFont* fromMissCtx(void* ctx) { return static_cast<SdCardFont*>(ctx); }
  uint8_t resolveStyle(uint8_t style) const { return style; }
  bool hasAdvanceTable() const { return false; }
  uint16_t getAdvance(uint32_t, uint8_t) const { return 0; }
  const EpdFont* getEpdFont(uint8_t) const { return nullptr; }
  bool isOverflowGlyph(const EpdGlyph*) const { return false; }
  const uint8_t* getOverflowBitmap(const EpdGlyph*) const { return nullptr; }
  int buildAdvanceTable(const char*, uint8_t, const char*) { return 0; }
  int buildAdvanceTablePacked(const char* const*, const size_t*, size_t, bool, bool, uint8_t, const char*) { return 0; }
  template <typename... Args>
  int prewarm(Args...) {
    return 0;
  }
  void clearCache() {}
};
