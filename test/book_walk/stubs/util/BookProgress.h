#pragma once

#include <map>
#include <string>

#include "FakeHash.h"

namespace fake {
inline std::map<std::string, int> ownProgress;
}  // namespace fake

inline int loadOwnBookProgress(const std::string& path) {
  const auto found = fake::ownProgress.find(path);
  return found == fake::ownProgress.end() ? -1 : found->second;
}
inline bool hasBookCache(const std::string& path) { return path.ends_with(".epub"); }
inline std::string bookCachePath(const std::string& path) {
  return hasBookCache(path) ? "/.crosspoint/epub_" + fakeHashHex(path).substr(0, 8) : std::string();
}
inline std::string bookCachePath(const std::string& path, const std::string&) { return bookCachePath(path); }
