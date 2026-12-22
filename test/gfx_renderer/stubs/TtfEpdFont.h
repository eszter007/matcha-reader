#pragma once

// No test registers a vector font; the renderer only has to compile against one.

#include <EpdFontFamily.h>

#include <cstddef>
#include <cstdint>

class TtfEpdFont {
 public:
  uint16_t pointSize() const { return 0; }
  const TtfEpdFont* root() const { return this; }
  bool loadVariantOf(TtfEpdFont&, uint16_t, bool, size_t, uint16_t) { return false; }
  EpdFontFamily family() const { return EpdFontFamily(0, nullptr); }
  void releaseResidentCaches() {}
};
