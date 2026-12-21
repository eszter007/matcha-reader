#pragma once

#include <string>

#include "FakeHash.h"

inline bool hasBookCache(const std::string& path) { return path.ends_with(".epub"); }
inline std::string bookCachePath(const std::string& path) {
  return hasBookCache(path) ? "/.crosspoint/epub_" + fakeHashHex(path).substr(0, 8) : std::string();
}
inline std::string bookCachePath(const std::string& path, const std::string&) { return bookCachePath(path); }
