#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "util/RecentPages.h"

class Epub;
struct ProgressChangeResult;

// Earlier places in the open book the reader can return to: where followed links were tapped, where
// the last jump started (Jump Back), and the pages read last (Recent Pages). It only keeps the places
// and their files; the activity moves to them.
// Links and the jump origin belong to the loop task. The jump origin is also read while a panel is
// drawn, so the caller holds the render lock for setJumpOrigin(). Recent pages are also noted on the
// render task and have their own lock.
class ReaderPlaces {
 public:
  // links.bin, jump.bin and recent.bin in the book's cache folder. They are written when the book
  // closes or is released for a sync. The first two are removed on load: an unclean shutdown must
  // not bring back old places.
  // verticalBook: the book is read in vertical layout (see RecentPages::deserialize()).
  void load(const std::string& cachePath, int spineCount, bool verticalBook);
  void save(const std::string& cachePath) const;

  struct Link {
    int spineIndex = 0;
    int page = 0;
    std::optional<uint32_t> text;  // where the page starts: finds it again when the chapter is laid out anew
  };
  bool hasLink() const { return linkDepth > 0; }
  // When full, the oldest link is dropped, so popLink() always returns the newest.
  void pushLink(const Link& link);
  std::optional<Link> popLink();

  // Where the last explicit jump (chapter, percent, bookmark, clipping, chapter skip) started.
  // Jump Back returns there and sets the page it leaves, so a second Jump Back undoes it.
  struct JumpOrigin {
    int spineIndex = 0;
    int page = 0;
    int totalPages = 0;
    int bookPercent = 0;
    std::optional<uint32_t> visibleTextOffset;
  };
  bool hasJumpOrigin() const { return jumpOrigin.has_value(); }
  void setJumpOrigin(const JumpOrigin& origin) { jumpOrigin = origin; }
  // False without an origin; target is then unchanged.
  bool jumpBackTarget(ProgressChangeResult& target) const;
  // Jump Back's menu value ("42%"); empty without an origin.
  void formatJumpBackTarget(char* buf, size_t size) const;

  // Records the page on screen. bookPage is 1-based in the whole book, 0 = unknown.
  void noteRecentPage(int spineIndex, int page, int pageCount, int bookPage, uint8_t percent,
                      std::optional<uint32_t> offset);
  bool hasRecentPages() const;
  // Places before the page on screen, as "Chapter · Page 3 · 21:14"; empty when there are none.
  // Takes the render lock to read the chapter names.
  std::vector<std::string> recentPageLabels(const Epub* epub) const;
  // index as in recentPageLabels(). False when there is no such place; target is then unchanged.
  bool recentPageTarget(int index, ProgressChangeResult& target) const;

 private:
  static constexpr int MAX_LINKS = 3;

  void saveLinks(const std::string& cachePath) const;
  void loadLinks(const std::string& cachePath, int spineCount);
  void saveJumpOrigin(const std::string& cachePath) const;
  void loadJumpOrigin(const std::string& cachePath, int spineCount, bool verticalBook);
  void saveRecentPages(const std::string& cachePath) const;
  void loadRecentPages(const std::string& cachePath, int spineCount, bool verticalBook);

  Link links[MAX_LINKS];
  int linkDepth = 0;
  std::optional<JumpOrigin> jumpOrigin;
  RecentPages recentPages;  // guarded by recentPagesMutex in ReaderPlaces.cpp
};
