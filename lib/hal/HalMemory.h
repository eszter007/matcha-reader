#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

class HalMemory {
 public:
  struct HeapStats {
    size_t freeBytes;
    size_t totalBytes;
    size_t minFreeBytes;
    size_t largestBlockBytes;
  };

  struct PsramDeleter {
    void operator()(uint8_t* buffer) const;
  };
  using PsramBuffer = std::unique_ptr<uint8_t[], PsramDeleter>;
  // Never falls back to internal RAM. Null on allocation failure or absent PSRAM.
  static PsramBuffer allocatePsram(size_t bytes);

  // Default-capability memory includes PSRAM when registered with the allocator.
  static HeapStats getDefaultHeap();
  static HeapStats getInternalHeap();
  static HeapStats getPsramHeap();
  // Largest block / free bytes that a plain malloc or new of `bytes` can use. With PSRAM in the
  // malloc pool, requests at or above CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL go to PSRAM first, so the
  // internal-only ESP.getMaxAllocHeap() undercounts them. Internal RAM otherwise, which equals
  // ESP.getMaxAllocHeap() / ESP.getFreeHeap(). Keep internal checks for Wi-Fi, TLS and DMA memory.
  static size_t largestBlockFor(size_t bytes);
  static size_t freeBytesFor(size_t bytes);
  // Whether this board has PSRAM to use. Constant false on builds without it, so the code it guards
  // compiles out there.
#ifdef BOARD_HAS_PSRAM
  static bool hasPsram() { return getPsramHeap().totalBytes > 0; }
#else
  static constexpr bool hasPsram() { return false; }
#endif
};
