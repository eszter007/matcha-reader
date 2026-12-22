#pragma once

struct RenderLock {
  inline static int held = 0;
  RenderLock() { ++held; }
  ~RenderLock() { --held; }
};
