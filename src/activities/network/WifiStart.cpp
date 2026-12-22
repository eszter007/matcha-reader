#include "WifiStart.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>

#include "DeepSleep.h"
#include "SdCardFontSystem.h"
#include "activities/RenderLock.h"

bool wifistart::makeRoom(GfxRenderer& renderer, const char* tag, const HeapFloor floor, const Release release) {
  {
    RenderLock lock;
    if (release == Release::AllFonts) {
      sdFontSystem.releaseAllResidentFonts(renderer);
    } else if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->releaseAllFontMemory();
    }
  }
  const uint32_t freeBytes = ESP.getFreeHeap();
  const uint32_t largestBlock = ESP.getMaxAllocHeap();
  if (freeBytes >= floor.freeBytes && largestBlock >= floor.largestBlock) return true;
  LOG_ERR(tag, "Low heap before Wi-Fi (%u free, %u max block)", freeBytes, largestBlock);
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
  RenderLock lock;
  sdFontSystem.ensureLoaded(renderer);
}
