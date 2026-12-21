#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct Page;
struct VerticalPage;

// The chapters the tests describe, the state of the device, and what the code under test did.
struct FakeChapter {
  int pages = 10;
};

struct FakeReader {
  uint32_t freeHeap = 1 << 20;
  uint32_t maxAlloc = 1 << 20;
  unsigned long now = 10000;
  bool psram = false;
  std::map<int, FakeChapter> chapters;

  // Fonts
  int lookahead = 1;
  bool cacheHasRoom = true;
  uint32_t starvedGlyphs = 0;
  int allReleased = 0;
  int renderReleased = 0;
  int cacheCleared = 0;
  std::vector<int> stylesLoaded;
  std::vector<int> scanned;  // pages drawn in a glyph scan
};

inline FakeReader fake;
