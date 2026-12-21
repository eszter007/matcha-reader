#pragma once

#include <cstddef>
#include <string>

// Four chapters of 100, 200, 300 and 400 bytes.
class Epub {
 public:
  std::string getPath() const { return "/book.epub"; }
  std::string getCachePath() const { return "/cache"; }
  size_t getBookSize() const { return 1000; }
  size_t getCumulativeSpineItemSize(const int spine) const {
    return static_cast<size_t>(50 * (spine + 1) * (spine + 2));
  }
  size_t getSpineItemSize(const int spine) const { return static_cast<size_t>(100 * (spine + 1)); }
};
