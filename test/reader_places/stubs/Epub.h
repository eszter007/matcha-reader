#pragma once

#include <string>
#include <vector>

// Only the chapter names that ReaderPlaces reads: one entry per spine item, "" = not in the contents.
class Epub {
 public:
  struct TocEntry {
    std::string title;
  };
  std::vector<std::string> chapters;
  int getTocIndexForSpineIndex(const int spineIndex) const { return chapters.at(spineIndex).empty() ? -1 : spineIndex; }
  TocEntry getTocItem(const int tocIndex) const { return {chapters.at(tocIndex)}; }
};
