#pragma once

#include <algorithm>
#include <string>

inline std::string flatName(std::string path) {
  std::replace(path.begin(), path.end(), '/', '_');
  return path;
}
inline std::string bookCachePath(const std::string& path, const std::string&) {
  return "/.crosspoint/epub" + flatName(path);
}
