#pragma once

#include <string>

struct FakeRecentBooks {
  std::string oldPath, newPath, oldCache, newCache;
  int updates = 0;
  void updatePath(const std::string& from, const std::string& to, const std::string& fromCache,
                  const std::string& toCache) {
    oldPath = from;
    newPath = to;
    oldCache = fromCache;
    newCache = toCache;
    ++updates;
  }
};
inline FakeRecentBooks RECENT_BOOKS;
