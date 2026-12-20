#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "CallRef.h"

class BookCharCounts;
class Epub;
class GfxRenderer;
struct ReaderRenderSpec;

// Page numbers across the ToC chapter and the whole book, for the status bar, the menu and jumps.
//
// The ToC chapter: spine files without their own ToC entry (inline illustration files etc.) inherit the
// previous entry's tocIndex, so "page X/Y" runs to the next real chapter and does not restart at every file.
//
// Book progress counts pages (pages read / total pages, like Apple Books). Furigana markup inflates the
// byte share of ruby-dense chapters, so a byte model lags several percent behind on Japanese books.
//
// Real page counts come from the headers of the chapters' page caches; the other files are estimated from
// their byte share, which gets more exact as chapters are laid out.
class BookPageTotals {
 public:
  // What the totals depend on. The same key gives the same totals until the character counts change.
  struct Key {
    int spine = -1;
    // The raw watermark, which advances while a build lays pages out.
    int livePages = -1;
    // The chapter's estimated total. Inside a build slice the watermark stays put while this moves.
    int liveTotal = -1;
    bool vertical = false;
    // A build holds the card: the caches are not probed, so the totals are worked out again after it.
    bool building = false;
    bool wantChars = false;

    bool operator==(const Key&) const = default;
  };
  struct Source {
    Source(const std::shared_ptr<Epub>& epub, GfxRenderer& renderer, const BookCharCounts& counted, uint32_t liveChars,
           const CallRef<ReaderRenderSpec>& spec)
        : epub(epub), renderer(renderer), counted(counted), liveChars(liveChars), spec(spec) {}

    const std::shared_ptr<Epub>& epub;
    GfxRenderer& renderer;
    const BookCharCounts& counted;          // counts kept across sessions, for files not laid out
    uint32_t liveChars;                     // characters of the file on screen, 0 = not known yet
    const CallRef<ReaderRenderSpec>& spec;  // the layout a page cache must match; asked per probed cache
  };
  // Characters in the files ahead of the one on screen and in all files, for the ToC chapter and
  // for the book. A file with no known count is scaled from its size, which marks it estimated.
  struct CharTotals {
    uint32_t chapterBefore = 0;
    uint32_t chapterTotal = 0;
    uint32_t bookBefore = 0;
    uint32_t bookTotal = 0;
    bool chapterEstimated = false;
    bool bookEstimated = false;
    bool valid = false;
  };
  struct Place {
    int spine = 0;
    float fraction = 0.0f;  // 0-1 within the file
  };

  bool upToDate(const Key& wanted) const { return key == wanted; }
  void update(const Key& wanted, const Source& source);

  // False until one real page count is known. Book pages are then 0 and the caller weighs by bytes.
  bool known() const { return bookPagesTotal > 0; }

  // For the file on screen. sectionPage is 1-based in the file. The percent only while known().
  float bookPercent(const int sectionPage) const {
    return 100.0f * static_cast<float>(bookPagesBefore + sectionPage) / static_cast<float>(bookPagesTotal);
  }
  int chapterPage(const int sectionPage) const { return chapterPagesBefore + sectionPage; }
  int chapterPages(int sectionPage) const;                 // never less than chapterPage()
  float chapterEnd() const { return chapterEndProgress; }  // book progress (0-1) where the ToC chapter ends
  const CharTotals& chars() const { return charTotals; }

  // For any file. 1-based page in the whole book, 0 while not known().
  int bookPageFor(int spine, int sectionPage) const;
  // Only while known().
  float percentOfBookPage(const int bookPage) const {
    return 100.0f * static_cast<float>(bookPage) / static_cast<float>(bookPagesTotal);
  }
  // Percent up to and including `page` (0-based) of a file laid out in pageCount pages; -1 when not known.
  float percentForPage(int spine, int page, int pageCount) const;
  // Only while known().
  Place placeAtPercent(int percent) const;

 private:
  struct KnownPages {
    size_t bytes = 0;
    uint32_t pages = 0;
  };
  // The spine files from `first` to `last` belong to one ToC chapter.
  struct SpineRange {
    int first;
    int last;
  };
  static SpineRange chapterFiles(const Epub& epub, int spine);

  void resetTotals(const Epub* epub);
  void sizeTables(int spineCount, bool modeChanged);
  KnownPages collectPages(const Source& source, int spineCount);
  bool probeCache(const Source& source, int spine);
  void sumChars(const Source& source, int spineCount);
  void estimatePages(const Epub& epub, int spineCount, const KnownPages& knownPages);
  void sumChapterPages(const Epub& epub);

  bool hasRealPages(const int spine) const {
    return spinePagesReal[spine] > 0 && spinePagesReal[spine] != PROBE_FAILED;
  }

  static constexpr uint16_t PROBE_FAILED = 0xFFFF;  // no usable cache; not probed again this session

  Key key;
  std::vector<uint16_t> spinePagesReal;       // 0 = not probed yet
  std::vector<uint16_t> spinePagesEffective;  // real or byte-estimated, never 0; empty while not known()
  // Characters per file from its page cache, 0 = not known. Filled only while the count is wanted.
  std::vector<uint32_t> spineCharsReal;
  CharTotals charTotals;
  int chapterPagesBefore = 0;
  int chapterPagesTotal = 0;
  float chapterEndProgress = 1.0f;
  int bookPagesBefore = 0;
  int bookPagesTotal = 0;
};
