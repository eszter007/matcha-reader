#pragma once

#include <map>
#include <string>

#include "FakeHash.h"
#include "HalStorage.h"

namespace fake {
inline std::map<std::string, int> ownProgress;
}  // namespace fake

inline int loadOwnBookProgress(const std::string& path) {
  const auto found = fake::ownProgress.find(path);
  return found == fake::ownProgress.end() ? -1 : found->second;
}
// A manga folder has a cache too, and is known by its files, which a book being renamed has at `identityPath`.
inline std::string bookCachePath(const std::string& path, const std::string& identityPath) {
  if (path.ends_with(".epub")) return "/.crosspoint/epub_" + fakeHashHex(path).substr(0, 8);
  if (path.ends_with(".xtc")) return "/.crosspoint/xtc_" + fakeHashHex(path).substr(0, 8);
  if (Storage.exists((identityPath + "/panels.idx").c_str())) {
    return "/.crosspoint/manga_" + fakeHashHex(path).substr(0, 8);
  }
  return {};
}
inline std::string bookCachePath(const std::string& path) { return bookCachePath(path, path); }
inline bool hasBookCache(const std::string& path) { return !bookCachePath(path).empty(); }
