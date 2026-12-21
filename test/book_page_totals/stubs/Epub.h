#pragma once

#include <string>

#include "FakeBook.h"

class Epub {
 public:
  int getSpineItemsCount() const { return static_cast<int>(fake.bytes.size()); }
  size_t getCumulativeSpineItemSize(const int spine) const {
    size_t sum = 0;
    for (int i = 0; i <= spine; i++) sum += fake.bytes[i];
    return sum;
  }
  size_t getSpineItemSize(const int spine) const { return fake.bytes[spine]; }
  int getTocIndexForSpineIndex(const int spine) const { return fake.toc[spine]; }
  float calculateProgress(const int spine, const float fraction) const {
    const size_t before = spine > 0 ? getCumulativeSpineItemSize(spine - 1) : 0;
    const size_t all = getCumulativeSpineItemSize(getSpineItemsCount() - 1);
    return (static_cast<float>(before) + fraction * static_cast<float>(fake.bytes[spine])) / static_cast<float>(all);
  }
  std::string getCachePath() const { return "/cache"; }
};
