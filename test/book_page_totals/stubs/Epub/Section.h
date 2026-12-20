#pragma once

#include <memory>

#include "../Epub.h"
#include "ReaderRenderSpec.h"

class GfxRenderer;

template <bool Vertical>
class FakeSection {
 public:
  FakeSection(const std::shared_ptr<Epub>&, const int spine, GfxRenderer&) : spine(spine) {}
  bool loadSectionFile(const ReaderRenderSpec&) {
    fake.probes.push_back(spine);
    const FakeCache& cache = (Vertical ? fake.vertical : fake.horizontal).at(spine);
    pageCount = cache.pages;
    readableChars = cache.chars;
    return cache.loads;
  }
  int pageCount = 0;
  uint32_t readableChars = 0;

 private:
  int spine;
};

using Section = FakeSection<false>;
