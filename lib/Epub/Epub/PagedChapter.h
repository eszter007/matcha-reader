#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "FootnoteEntry.h"

// What a chapter laid out into pages knows in either reading direction. Section (horizontal) and
// VerticalSection (vertical) answer these the same way, so the reader asks the open chapter without
// testing which one it is. Loading, building and drawing pages stay in each class: their page types
// and build steps differ.
class PagedChapter {
 public:
  // Pages available to read; while a chapter is built, the pages laid out so far.
  uint16_t pageCount = 0;
  int currentPage = 0;
  // Chapter text totals, 0 until the chapter is laid out to its end: every visible codepoint
  // (the unit of the page offsets), and the same without furigana and whitespace.
  uint32_t visibleChars = 0;
  uint32_t readableChars = 0;

  virtual bool isBuilding() const = 0;
  // The chapter can go on past pageCount: it is being laid out, or only its first pages were saved.
  virtual bool mayHaveMorePages() const = 0;
  // Exact once the chapter is laid out, an estimate from the HTML parsed so far while it is built.
  virtual uint16_t estimatedTotalPages() const = 0;
  // pages[i] is the page of anchors[i], or -1 if it is not laid out yet or not in the chapter.
  virtual void findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const = 0;
  // The chapter's footnotes with the page of each, in document order, from its saved file. False, and an
  // empty list, when there is no such list or it cannot be read.
  virtual bool loadSectionFootnotes(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) const = 0;

 protected:
  PagedChapter() = default;
  // Never deleted through this type: the reader owns each chapter by its own class.
  ~PagedChapter() = default;
};
