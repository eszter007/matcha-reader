#pragma once

class FontDecompressor {
 public:
  void clearCache() {}
};

class FontCacheManager {
 public:
  void releaseAllFontMemory() {}
  FontDecompressor* getDecompressor() const { return nullptr; }
};
