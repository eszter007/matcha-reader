#pragma once

#include "FontDecompressor.h"

class FontCacheManager {
 public:
  void releaseAllFontMemory() {}
  FontDecompressor* getDecompressor() const { return nullptr; }
};
