#pragma once

#include <memory>
#include <string>

#include "CrossPointPosition.h"
#include "GfxRenderer.h"
#include "activities/RenderLock.h"

class Epub;

struct ProgressMapper {
  struct Saved {
    std::string xpath;
    float percentage;
  };
  inline static CrossPointPosition mapped{};
  inline static bool ranLockedAndLent = false;
  static CrossPointPosition toCrossPoint(const std::shared_ptr<Epub>&, const Saved&, GfxRenderer& renderer, int, int) {
    ranLockedAndLent = RenderLock::held == 1 && renderer.lent;
    return mapped;
  }
};
