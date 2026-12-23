#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

// The chapters the tests describe, the state of the device, and what the code under test did.
struct FakeReader {
  uint32_t freeHeap = 1 << 20;
  uint32_t maxAlloc = 1 << 20;
  unsigned long now = 10000;
  bool psram = false;
  bool buttonDown = false;
  int queuedRenders = 0;
  std::map<int, int> pagesOnCard;  // laid out chapters and their page counts

  // Building chapters
  std::set<int> partial;   // laid out only in part
  std::vector<int> built;  // every chapter a build was started for
  bool unpacked = false;   // the HTML of every chapter is on the card
  bool buildsFail = false;
  int buildSteps = 3;
  std::function<void()> onBuildStep;

  // Fonts
  int lookahead = 1;
  bool cacheHasRoom = true;
  uint32_t starvedGlyphs = 0;
  int allReleased = 0;
  int renderReleased = 0;
  int cacheCleared = 0;
  std::vector<int> stylesLoaded;
  std::vector<int> scanned;  // pages drawn in a glyph scan

  // Pictures: one on every page, named by chapter and page ("3/5")
  std::vector<std::string> warmed;  // every decode that was tried
  std::set<std::string> broken;     // cannot be decoded
  std::set<std::string> cached;     // decoded before
  bool needsLoan = false;
  bool deferred = false;  // the page on screen shows a placeholder
  bool stashWorks = true;
  int loans = 0;
  bool decodeFailed = false;  // the last page drawn missed a picture
  int cacheReleases = 0;
  std::function<void()> onWarm;  // runs during each decode, like another task would
};

inline FakeReader fake;

inline std::string pictureName(const int spine, const int page) {
  return std::to_string(spine) + "/" + std::to_string(page);
}
