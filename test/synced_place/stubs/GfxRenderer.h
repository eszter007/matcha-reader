#pragma once

class GfxRenderer {
 public:
  bool lent = false;
  struct FrameBufferLoan {
    explicit FrameBufferLoan(GfxRenderer& renderer) : renderer(renderer) { renderer.lent = true; }
    ~FrameBufferLoan() { renderer.lent = false; }
    GfxRenderer& renderer;
  };
};
