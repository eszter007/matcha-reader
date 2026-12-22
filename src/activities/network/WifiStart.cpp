#include "WifiStart.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include "DeepSleep.h"
#include "SdCardFontSystem.h"
#include "activities/RenderLock.h"

namespace {
// Home and the library lists ask for their companion only when they open, and a release forgets it.
CjkScript releasedUiScript = CjkScript::None;
}  // namespace

bool wifistart::makeRoom(GfxRenderer& renderer, const char* tag, const HeapFloor floor, const Release release,
                         void (*beforeReload)()) {
  {
    RenderLock lock;
    if (release == Release::AllFonts) {
      releasedUiScript = sdFontSystem.uiCjkNeeded();
      sdFontSystem.releaseAllResidentFonts(renderer);
    } else if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->releaseAllFontMemory();
    }
  }
  const uint32_t freeBytes = ESP.getFreeHeap();
  const uint32_t largestBlock = ESP.getMaxAllocHeap();
  if (freeBytes >= floor.freeBytes && largestBlock >= floor.largestBlock) return true;
  LOG_ERR(tag, "Low heap before Wi-Fi (%u free, %u max block)", freeBytes, largestBlock);
  if (beforeReload) beforeReload();
  reloadFonts(renderer);
  return false;
}

std::unique_ptr<WifiSelectionActivity> wifistart::makeScreen(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                             const char* tag, const HeapFloor floor,
                                                             const Release release) {
  if (!makeRoom(renderer, tag, floor, release)) return nullptr;
  auto screen = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!screen) {
    LOG_ERR(tag, "OOM: Wi-Fi selection");
    reloadFonts(renderer);
  }
  return screen;
}

void wifistart::reloadFonts(GfxRenderer& renderer) {
  if (isDeepSleepStarted()) return;  // the sleep screen needs the heap
  if (WiFi.getMode() != WIFI_MODE_NULL) return;
  RenderLock lock;
  sdFontSystem.ensureLoaded(renderer);
  if (releasedUiScript != CjkScript::None) sdFontSystem.setUiCjkNeeded(renderer, releasedUiScript);
  releasedUiScript = CjkScript::None;
}
