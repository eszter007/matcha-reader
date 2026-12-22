#pragma once

#include "FontCacheManager.h"

class GfxRenderer {
 public:
  FontCacheManager* getFontCacheManager() { return &fonts; }
  bool hasFrameBuffer() const { return true; }
  bool frameBufferContentsStale() const { return stale; }
  void markFrameBufferContentsRestored() { stale = false; }
  uint8_t* getFrameBuffer() { return frame; }
  size_t getBufferSize() const { return sizeof(frame); }

  // The buffer comes back white.
  struct FrameBufferLoan {
    explicit FrameBufferLoan(GfxRenderer& renderer) {
      ++fake.loans;
      renderer.stale = true;
    }
  };

 private:
  FontCacheManager fonts;
  uint8_t frame[8] = {};
  bool stale = false;
};
