#pragma once

#include <string>
#include <vector>

struct FakeRecentBooks {
  std::vector<std::string> moved;  // new paths
  void updatePath(const std::string&, const std::string& newPath, const std::string&, const std::string&) {
    moved.push_back(newPath);
  }
};
inline FakeRecentBooks fakeRecentBooks;
#define RECENT_BOOKS fakeRecentBooks
