#pragma once

#include "VerticalParsedText.h"

class VerticalSection {
 public:
  uint16_t pageCount = 10;
  int currentPage = 0;
  int imagePage = -1;
  // One slot, as in the real class.
  const VerticalPage* getPage(const int page) const {
    slot = {};
    slot.index = page;
    slot.image = page == imagePage;
    return &slot;
  }

 private:
  mutable VerticalPage slot;
};
