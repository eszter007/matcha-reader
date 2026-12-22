#pragma once

#include "FontDecompressor.h"

struct EpdFontFamily {
  enum Style { REGULAR = 0 };
};

struct FontCacheManager {
  struct PrewarmScope {
    bool endScanAndPrewarm() { return fake.cacheHasRoom; }
    void release() {}
  };
  mutable FontDecompressor decompressor;
  FontDecompressor* getDecompressor() const { return &decompressor; }
  void releaseAllFontMemory() { ++fake.allReleased; }
  void releaseRenderMemory() { ++fake.renderReleased; }
  void clearCache() { ++fake.cacheCleared; }
  void prewarmCache(int, const char*, const uint8_t styleMask, bool) { fake.stylesLoaded.push_back(styleMask); }
  int getIdleLookaheadPages(int) const { return fake.lookahead; }
  PrewarmScope createPrewarmScope(bool = false) { return {}; }
};
