#include <GfxRenderer/FontCacheManager.h>

void FontCacheManager::clearCache() {}
bool FontCacheManager::isScanning() const { return false; }
void FontCacheManager::recordText(const char*, int, EpdFontFamily::Style) {}
bool FontCacheManager::prewarmCache(int, const char*, uint8_t, bool) { return false; }
