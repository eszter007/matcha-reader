#pragma once

#include "FontCacheManager.h"

class GfxRenderer {
 public:
  FontCacheManager* getFontCacheManager() { return &fonts; }

 private:
  FontCacheManager fonts;
};
