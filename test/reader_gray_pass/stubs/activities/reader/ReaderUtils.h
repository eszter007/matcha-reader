#pragma once

#include <GfxRenderer.h>

namespace ReaderUtils {
inline void displayWithRefreshCycle(const GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  renderer.add("show");
  pagesUntilFullRefresh--;
}
}  // namespace ReaderUtils
