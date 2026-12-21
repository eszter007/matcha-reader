#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

// The book and the SD card the tests describe, and what was read from them.
struct FakeCache {
  int pages = 0;
  uint32_t chars = 0;
  bool loads = true;
};

struct FakeBook {
  std::vector<size_t> bytes;
  std::vector<int> toc;
  std::map<int, FakeCache> horizontal;
  std::map<int, FakeCache> vertical;
  std::vector<std::string> extraFiles;  // other names in the cache folder
  bool folderExists = true;
  bool folderOpens = true;
  int listingCutAfter = -1;  // the listing ends early after this many names, as when the heap runs out
  int listings = 0;
  std::vector<int> probes;
};

inline FakeBook fake;
