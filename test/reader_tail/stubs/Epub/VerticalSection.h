#pragma once

#include <memory>

#include "FakeReader.h"
#include "ReaderRenderSpec.h"
#include "VerticalParsedText.h"

class GfxRenderer;
class Epub;

class VerticalSection {
 public:
  VerticalSection(const std::shared_ptr<Epub>&, const int spine, GfxRenderer&) : spine(spine) {}
  uint16_t pageCount = 0;
  int currentPage = 0;
  int imagePage = -1;  // this page is a picture, the others are text
  bool loadSectionFile(const ReaderRenderSpec&) {
    const auto found = fake.pagesOnCard.find(spine);
    if (found == fake.pagesOnCard.end()) return false;
    pageCount = static_cast<uint16_t>(found->second);
    return true;
  }
  void setBuildCancelHook(const void* ctx, bool (*cancel)(const void*)) {
    cancelCtx = ctx;
    shouldCancel = cancel;
  }
  bool createSectionFile(const ReaderRenderSpec&) {
    fake.built.push_back(spine);
    if (fake.buildsFail) return false;
    for (int step = 0; step < fake.buildSteps; step++) {
      if (fake.onBuildStep) fake.onBuildStep();
      cancelled = shouldCancel(cancelCtx);
      if (cancelled) return false;
    }
    fake.pagesOnCard[spine] = 20;
    return true;
  }
  bool lastBuildCancelled() const { return cancelled; }
  // One slot, as in the real class.
  const VerticalPage* getPage(const int page) const {
    slot = {};
    if (page == imagePage) slot.imagePath = pictureName(spine, page);
    return &slot;
  }

 private:
  int spine;
  const void* cancelCtx = nullptr;
  bool (*shouldCancel)(const void*) = nullptr;
  bool cancelled = false;
  mutable VerticalPage slot;
};
