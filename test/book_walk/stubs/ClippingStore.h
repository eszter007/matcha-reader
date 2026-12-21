#pragma once

#include <string>

#include "HalStorage.h"

// Only the rename: the store's own files are not part of these tests.
class ClippingStore {
 public:
  static bool moveBook(const std::string& from, const std::string& to) {
    return Storage.rename(from.c_str(), to.c_str());
  }
};
