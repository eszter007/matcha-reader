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
  // One slot, as in the real class.
  const VerticalPage* getPage(const int page) const {
    slot = {};
    if (page == imagePage) slot.imagePath = pictureName(spine, page);
    return &slot;
  }

 private:
  int spine;
  mutable VerticalPage slot;
};
