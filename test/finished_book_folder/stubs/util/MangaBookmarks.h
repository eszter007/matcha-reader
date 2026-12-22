#pragma once

#include <string>

namespace mangabookmarks {
inline std::string copiesFor;
inline bool copied = true;
inline bool giveCopies(const std::string& bookPath, const char*) {
  copiesFor = bookPath;
  return copied;
}
}  // namespace mangabookmarks
