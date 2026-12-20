#pragma once

#include "FontDecompressor.h"

class FontCacheManager {
 public:
  FontDecompressor* getDecompressor() const { return nullptr; }
  void releaseAllFontMemory() {}
};
