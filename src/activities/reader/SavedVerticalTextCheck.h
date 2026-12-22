#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "BookmarkEntry.h"

class VerticalSection;

// Saved highlights and bookmarks whose text offsets come from older firmware or from a sync. Older firmware
// counted each <br> and gaiji replacement in a vertical book and left out entities, and gave each part of a split
// Latin phrase the offset of the phrase, so such an offset can lie before or after its text. Once a vertical chapter is
// laid out, each one of the chapter is checked against the text it saved. It stays when the text is at its offset. It
// moves when the text is found nearby and only one place is nearest, and a highlight's end can move with its start or
// by itself. Otherwise it stays as it is. Either way it is marked checked, so this runs once.
class SavedVerticalTextCheck {
 public:
  // How long the page must have been shown before a step runs.
  static constexpr unsigned long REST_MS = 1500;

  // Every record of this chapter is checked, or the chapter cannot be checked now.
  bool done(const int spine) const { return doneSpine_ == spine; }
  // Checks one record of the chapter, and saves the records once none is left. Call while `section` is laid
  // out completely and nothing else uses its page cache. Highlights are saved in ClippingStore, bookmarks with
  // BookmarkFile under bookPath.
  void step(const VerticalSection& section, int spine, const std::string& bookPath,
            std::vector<BookmarkEntry>& bookmarks);

 private:
  void save(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks);

  int doneSpine_ = -1;
  int spine_ = -1;  // the chapter being checked
  bool clippingsChanged_ = false;
  bool bookmarksChanged_ = false;
};
