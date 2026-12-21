#include "BookPageTotals.h"

#include <DirListing.h>
#include <Epub.h>
#include <Epub/ReaderRenderSpec.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <string>

#include "BookCharCounts.h"

namespace {

// Which spine files have a page cache, from one directory listing: a failed open per missing file is a
// path lookup each, ~5 ms on SD, which adds up to seconds in a book with a file per chapter (a Bible has
// 1191). Listed on the first question, so nothing is read when no file is left to probe.
class CacheListing {
 public:
  CacheListing(const Epub& epub, const bool vertical, const int spineCount)
      : epub(epub), vertical(vertical), spineCount(spineCount) {}

  bool has(const int spine) {
    if (present.empty()) list();
    return present[spine];
  }
  // A folder that is not there is an answer (no chapter is cached); one that exists but could not be
  // listed is not, and must not be remembered as "no caches".
  bool failed() const { return listingFailed; }

 private:
  void list() {
    present.assign(spineCount, false);
    const std::string dirPath = epub.getCachePath() + (vertical ? "/vsections" : "/sections");
    HalFile dir;
    if (Storage.exists(dirPath.c_str())) {
      dir = Storage.open(dirPath.c_str());
      listingFailed = !dir || !dir.isDirectory();
      if (listingFailed) LOG_ERR("ERS", "Could not list %s; page counts stay estimated", dirPath.c_str());
    }
    if (!dir || listingFailed) return;
    char name[24];
    for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      entry.getName(name, sizeof(name));
      // "<spine>.bin"; anything else (a build's temporary file) is not a finished cache.
      char* end = nullptr;
      const long index = strtol(name, &end, 10);
      if (end != name && strcmp(end, ".bin") == 0 && index >= 0 && index < spineCount) present[index] = true;
    }
    if (listingCutShort(dir)) {
      LOG_ERR("ERS", "Listing of %s cut short; page counts stay estimated", dirPath.c_str());
      listingFailed = true;
    }
  }

  const Epub& epub;
  const bool vertical;
  const int spineCount;
  std::vector<bool> present;  // one bit per spine file
  bool listingFailed = false;
};

size_t spineBytes(const Epub& epub, const int spine) {
  const size_t before = spine >= 1 ? epub.getCumulativeSpineItemSize(spine - 1) : 0;
  return epub.getCumulativeSpineItemSize(spine) - before;
}

}  // namespace

void BookPageTotals::update(const Key& wanted, const Source& source) {
  const bool modeChanged = key.vertical != wanted.vertical;
  key = wanted;
  resetTotals(source.epub.get());
  if (!source.epub) return;
  const Epub& epub = *source.epub;
  const int spineCount = epub.getSpineItemsCount();
  if (spineCount <= 0) return;

  sizeTables(spineCount, modeChanged);
  const KnownPages knownPages = collectPages(source, spineCount);
  if (key.wantChars) sumChars(source, spineCount);
  // Nothing real to build a model from. After a mode switch no cache of the new mode may exist until its
  // first chapter is built, and one placeholder page per file would give nonsense like "~228/228 7600%".
  // Left empty, callers use byte weighting and per-file numbering until real counts arrive.
  if (knownPages.pages == 0) {
    LOG_DBG("ERS", "No real page counts yet (spine %d, %s), using byte-weighted progress", key.spine,
            key.vertical ? "vertical" : "horizontal");
    return;
  }
  estimatePages(epub, spineCount, knownPages);
  sumChapterPages(epub);
}

void BookPageTotals::resetTotals(const Epub* epub) {
  charTotals = {};
  chapterPagesBefore = 0;
  chapterPagesTotal = std::max(1, key.liveTotal);
  chapterEndProgress = epub ? epub->calculateProgress(key.spine, 1.0f) : 1.0f;
  bookPagesBefore = 0;
  bookPagesTotal = 0;
  spinePagesEffective.clear();
}

void BookPageTotals::sizeTables(const int spineCount, const bool modeChanged) {
  // A mode switch invalidates every count and every remembered probe failure: the two modes use
  // different cache files.
  if (modeChanged || static_cast<int>(spinePagesReal.size()) != spineCount) spinePagesReal.assign(spineCount, 0);
  // One allocation of 4 bytes per file, kept for the session like spinePagesReal. Files probed
  // before the count was wanted are probed again for their characters.
  if (key.wantChars && (modeChanged || static_cast<int>(spineCharsReal.size()) != spineCount)) {
    spineCharsReal.assign(spineCount, 0);
    spinePagesReal.assign(spineCount, 0);
  }
}

// The live chapter plus a header-only look into the page cache of every file not seen yet this session.
BookPageTotals::KnownPages BookPageTotals::collectPages(const Source& source, const int spineCount) {
  CacheListing caches(*source.epub, key.vertical, spineCount);
  KnownPages sum;
  for (int i = 0; i < spineCount; i++) {
    if (i == key.spine && key.liveTotal > 0) {
      spinePagesReal[i] = static_cast<uint16_t>(std::min(key.liveTotal, 0xFFFF));
    } else if (spinePagesReal[i] == 0 && !key.building) {
      // Skipped while a build holds the card: each open would queue behind the build's own SD traffic and
      // stall the menu or the status bar. Those files use the byte estimate until the build is done.
      // A failed probe is remembered, or every status bar would open all stale cache files again.
      const bool probed = caches.has(i) && probeCache(source, i);
      if (!probed && !caches.failed()) spinePagesReal[i] = PROBE_FAILED;
    }
    if (hasRealPages(i)) {
      sum.pages += spinePagesReal[i];
      sum.bytes += spineBytes(*source.epub, i);
    }
  }
  return sum;
}

bool BookPageTotals::probeCache(const Source& source, const int spine) {
  const auto read = [&](auto&& sibling) {
    if (!sibling.loadSectionFile(source.spec())) return false;
    spinePagesReal[spine] = sibling.pageCount;
    if (key.wantChars) spineCharsReal[spine] = sibling.readableChars;
    return true;
  };
  if (key.vertical) return read(VerticalSection(source.epub, spine, source.renderer));
  return read(Section(source.epub, spine, source.renderer));
}

void BookPageTotals::sumChars(const Source& source, const int spineCount) {
  if (source.liveChars > 0) spineCharsReal[key.spine] = source.liveChars;
  // Without the count of the file on screen there is no position to add the other files to.
  if (spineCharsReal[key.spine] == 0) return;

  const Epub& epub = *source.epub;
  const SpineRange chapter = chapterFiles(epub, key.spine);
  // Per range: characters of the files with a known count, bytes of the files without one.
  struct Sum {
    uint64_t chars = 0;
    uint64_t unknownBytes = 0;
  };
  Sum chapterBefore, chapterAll, bookBefore, bookAll;
  uint64_t knownChars = 0;
  uint64_t knownCharBytes = 0;
  size_t prevCumulative = 0;
  for (int i = 0; i < spineCount; i++) {
    const size_t cumulative = epub.getCumulativeSpineItemSize(i);
    const uint64_t bytes = cumulative - prevCumulative;
    prevCumulative = cumulative;
    uint32_t chars = spineCharsReal[i];
    bool known = chars > 0;
    if (!known && source.counted.get(i) != BookCharCounts::UNKNOWN) {
      chars = source.counted.get(i);
      known = true;
    }
    const auto add = [&](Sum& sum) {
      if (known) {
        sum.chars += chars;
      } else {
        sum.unknownBytes += bytes;
      }
    };
    if (known) {
      knownChars += chars;
      knownCharBytes += bytes;
    }
    add(bookAll);
    if (i < key.spine) add(bookBefore);
    if (i >= chapter.first && i <= chapter.last) add(chapterAll);
    if (i >= chapter.first && i < key.spine) add(chapterBefore);
  }
  const auto resolve = [&](const Sum& sum) {
    const uint64_t scaled =
        knownCharBytes > 0 ? (sum.unknownBytes * knownChars + knownCharBytes / 2) / knownCharBytes : 0;
    return static_cast<uint32_t>(std::min<uint64_t>(sum.chars + scaled, INT32_MAX));
  };
  charTotals.chapterBefore = resolve(chapterBefore);
  charTotals.chapterTotal = resolve(chapterAll);
  charTotals.bookBefore = resolve(bookBefore);
  charTotals.bookTotal = resolve(bookAll);
  charTotals.chapterEstimated = chapterAll.unknownBytes > 0;
  charTotals.bookEstimated = bookAll.unknownBytes > 0;
  charTotals.valid = true;
}

// Real counts where known; a byte share at the known files' pages per byte where not.
void BookPageTotals::estimatePages(const Epub& epub, const int spineCount, const KnownPages& knownPages) {
  spinePagesEffective.assign(spineCount, 1);
  for (int i = 0; i < spineCount; i++) {
    if (hasRealPages(i)) {
      spinePagesEffective[i] = spinePagesReal[i];
    } else if (knownPages.bytes > 0) {
      const uint64_t est =
          (static_cast<uint64_t>(spineBytes(epub, i)) * knownPages.pages + knownPages.bytes / 2) / knownPages.bytes;
      spinePagesEffective[i] = static_cast<uint16_t>(std::clamp<uint64_t>(est, 1, 0xFFFF));
    }
  }
  for (int i = 0; i < spineCount; i++) {
    if (i < key.spine) bookPagesBefore += spinePagesEffective[i];
    bookPagesTotal += spinePagesEffective[i];
  }
}

void BookPageTotals::sumChapterPages(const Epub& epub) {
  const SpineRange chapter = chapterFiles(epub, key.spine);
  // A chapter of one file keeps the per-file numbers of resetTotals().
  if (chapter.first == chapter.last) return;
  chapterEndProgress = epub.calculateProgress(chapter.last, 1.0f);
  int before = 0;
  int total = 0;
  for (int i = chapter.first; i <= chapter.last; i++) {
    if (i < key.spine) before += spinePagesEffective[i];
    total += spinePagesEffective[i];
  }
  chapterPagesBefore = before;
  chapterPagesTotal = std::max(1, total);
}

BookPageTotals::SpineRange BookPageTotals::chapterFiles(const Epub& epub, const int spine) {
  SpineRange range{spine, spine};
  const int tocIdx = epub.getTocIndexForSpineIndex(spine);
  if (tocIdx < 0) return range;  // no ToC entry covers this file
  const int spineCount = epub.getSpineItemsCount();
  while (range.first > 0 && epub.getTocIndexForSpineIndex(range.first - 1) == tocIdx) range.first--;
  while (range.last + 1 < spineCount && epub.getTocIndexForSpineIndex(range.last + 1) == tocIdx) range.last++;
  return range;
}

int BookPageTotals::chapterPages(const int sectionPage) const {
  return std::max(chapterPagesTotal, chapterPage(sectionPage));
}

int BookPageTotals::bookPageFor(const int spine, const int sectionPage) const {
  if (!known()) return 0;
  int before = 0;
  for (int i = 0; i < spine && i < static_cast<int>(spinePagesEffective.size()); i++) {
    before += spinePagesEffective[i];
  }
  return before + std::max(1, sectionPage);
}

float BookPageTotals::percentForPage(const int spine, const int page, const int pageCount) const {
  if (!known() || pageCount <= 0 || spine < 0 || spine >= static_cast<int>(spinePagesEffective.size())) return -1.0f;
  const int before = std::accumulate(spinePagesEffective.begin(), spinePagesEffective.begin() + spine, 0);
  // Counted like chapterPage(): the page itself is included. A bookmark saved under another
  // layout is scaled to the chapter's current page count.
  const int pageNumber = std::clamp(page + 1, 1, pageCount);
  const float inChapter = static_cast<float>(pageNumber) * spinePagesEffective[spine] / pageCount;
  return 100.0f * (before + inChapter) / static_cast<float>(bookPagesTotal);
}

BookPageTotals::Place BookPageTotals::placeAtPercent(const int percent) const {
  const int targetPage = std::clamp((percent * bookPagesTotal + 50) / 100, 1, bookPagesTotal);
  int before = 0;
  int spine = static_cast<int>(spinePagesEffective.size()) - 1;
  int pageInSpine = spinePagesEffective.back();
  for (size_t i = 0; i < spinePagesEffective.size(); i++) {
    if (targetPage <= before + spinePagesEffective[i]) {
      spine = static_cast<int>(i);
      pageInSpine = targetPage - before;
      break;
    }
    before += spinePagesEffective[i];
  }
  // The real page resolves after the chapter loads: an estimated count may differ from the built one.
  return {spine, static_cast<float>(pageInSpine - 1) / static_cast<float>(spinePagesEffective[spine])};
}
