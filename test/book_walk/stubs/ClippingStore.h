#pragma once

#include <string>

#include "HalStorage.h"

namespace fake {
inline void (*onMoveBook)() = nullptr;
}  // namespace fake

// Only the rename: the store's own files are not part of these tests.
class ClippingStore {
 public:
  static bool moveBook(const std::string& from, const std::string& to) {
    if (fake::onMoveBook) fake::onMoveBook();
    return Storage.rename(from.c_str(), to.c_str());
  }
  static bool deleteForFilePath(const std::string&, const std::string&) { return true; }
};
