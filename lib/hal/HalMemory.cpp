#include "HalMemory.h"

#include <esp_heap_caps.h>

#include <cstdint>

namespace {
uint32_t capsForMalloc([[maybe_unused]] const size_t bytes) {
#if defined(BOARD_HAS_PSRAM) && defined(CONFIG_SPIRAM_USE_MALLOC) && defined(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL)
  if (bytes >= CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) return MALLOC_CAP_DEFAULT;
#endif
  return MALLOC_CAP_INTERNAL;
}

HalMemory::HeapStats readHeapStats(uint32_t capabilities) {
  return {heap_caps_get_free_size(capabilities), heap_caps_get_total_size(capabilities),
          heap_caps_get_minimum_free_size(capabilities), heap_caps_get_largest_free_block(capabilities)};
}
}  // namespace

HalMemory::HeapStats HalMemory::getDefaultHeap() { return readHeapStats(MALLOC_CAP_DEFAULT); }

HalMemory::HeapStats HalMemory::getInternalHeap() { return readHeapStats(MALLOC_CAP_INTERNAL); }

size_t HalMemory::largestBlockFor(const size_t bytes) { return heap_caps_get_largest_free_block(capsForMalloc(bytes)); }

size_t HalMemory::freeBytesFor(const size_t bytes) { return heap_caps_get_free_size(capsForMalloc(bytes)); }

HalMemory::HeapStats HalMemory::getPsramHeap() { return readHeapStats(MALLOC_CAP_SPIRAM); }

void HalMemory::PsramDeleter::operator()(uint8_t* buffer) const { heap_caps_free(buffer); }

HalMemory::PsramBuffer HalMemory::allocatePsram(size_t bytes) {
  // Capability allocation is required to keep image caches out of internal RAM;
  // the owning handle releases this block through the matching heap API.
  return PsramBuffer(static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
}
