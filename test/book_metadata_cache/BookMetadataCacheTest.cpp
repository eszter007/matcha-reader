#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "Epub/parsers/TocNavParser.h"
#include "ZipFile.h"
#include "test/ScopedTempDir.h"

// Counting allocator: heap bytes allocated while `counting` is set and not yet freed.
namespace heap {
bool counting = false;
size_t live = 0;
size_t peak = 0;

struct alignas(std::max_align_t) Header {
  size_t size;
  bool counted;
};

void* allocate(const size_t size) {
  auto* header = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!header) return nullptr;
  header->size = size;
  header->counted = counting;
  if (counting) {
    live += size;
    if (live > peak) peak = live;
  }
  return header + 1;
}

void release(void* p) {
  if (!p) return;
  auto* header = static_cast<Header*>(p) - 1;
  if (header->counted) live -= header->size;
  std::free(header);
}
}  // namespace heap

void* operator new(const size_t size) {
  void* p = heap::allocate(size);
  if (!p) throw std::bad_alloc();
  return p;
}
void* operator new[](const size_t size) { return operator new(size); }
void* operator new(const size_t size, const std::nothrow_t&) noexcept { return heap::allocate(size); }
void* operator new[](const size_t size, const std::nothrow_t&) noexcept { return heap::allocate(size); }
void operator delete(void* p) noexcept { heap::release(p); }
void operator delete[](void* p) noexcept { heap::release(p); }
void operator delete(void* p, size_t) noexcept { heap::release(p); }
void operator delete[](void* p, size_t) noexcept { heap::release(p); }

namespace {

std::string chapterHref(const int i) { return "OEBPS/Text/chapter" + std::to_string(i) + ".xhtml"; }
// Empty chapters, some across the window edge at item 32, give equal running totals.
uint32_t chapterBytes(const int i) {
  return (i % 37 == 5 || (i >= 30 && i < 35)) ? 0 : 1500 + static_cast<uint32_t>(i) * 7919 % 30000;
}

// Writes book.bin through the cache's own writer; returns every chapter's cumulative size.
std::vector<uint32_t> buildBook(const std::string& dir, const int spineCount) {
  zipEntrySizes.clear();
  std::vector<uint32_t> cumulative;
  for (int i = 0; i < spineCount; i++) {
    zipEntrySizes[chapterHref(i)] = chapterBytes(i);
    cumulative.push_back((i > 0 ? cumulative.back() : 0) + chapterBytes(i));
  }
  BookMetadataCache cache(dir);
  EXPECT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  for (int i = 0; i < spineCount; i++) cache.createSpineEntry(chapterHref(i));
  EXPECT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  for (int i = 0; i < spineCount; i++) cache.createTocEntry("Chapter " + std::to_string(i), chapterHref(i), "", 1);
  EXPECT_TRUE(cache.endTocPass() && cache.endWrite());
  EXPECT_TRUE(cache.buildBookBin("book.epub", {}));
  EXPECT_TRUE(cache.cleanupTmpFiles());
  return cumulative;
}

}  // namespace

// A loaded book must not hold heap per chapter: 5,000 chapters may hold at most 1 KB more than 30.
TEST(BookMetadataCacheHeap, ResidentHeapDoesNotGrowWithSpineCount) {
  size_t resident[2] = {};
  for (const int spineCount : {30, 5000}) {
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    const std::vector<uint32_t> cumulative = buildBook(cacheDir, spineCount);
    BookMetadataCache cache(cacheDir);
    heap::live = 0;
    heap::counting = true;
    EXPECT_TRUE(cache.load());
    const size_t loaded = heap::live;
    for (int i = 0; i < spineCount; i++) EXPECT_EQ(cache.getCumulativeSize(i), cumulative[i]) << "spine " << i;
    EXPECT_EQ(heap::live, loaded) << spineCount << " chapters";
    heap::counting = false;
    resident[spineCount == 5000] = loaded;
  }
  EXPECT_LE(resident[1], resident[0] + 1024) << "30 chapters: " << resident[0] << " B";
}

// book.bin cut short inside a window: the window answers the total before it, never less.
TEST(BookMetadataCacheSizes, TruncatedWindowFallsBackToTheTotalBeforeIt) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  const std::vector<uint32_t> cumulative = buildBook(cacheDir, 100);
  const auto path = tempDir.path() / "book.bin";
  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const size_t href = bytes.find(chapterHref(64));
  ASSERT_NE(href, std::string::npos);
  BookMetadataCache cache(cacheDir);
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getCumulativeSize(0), cumulative[0]);
  std::filesystem::resize_file(path, href + chapterHref(64).size());  // just before item 64's size
  EXPECT_EQ(cache.getCumulativeSize(63), cumulative[63]);
  EXPECT_EQ(cache.getCumulativeSize(64), cumulative[63]);
  // A lookup into that window tries the refill once and keeps the fallback; the next lookup retries.
  for (int attempt = 0; attempt < 2; attempt++) {
    const int opens = Storage.readOpens;
    EXPECT_EQ(cache.getSpineIndexForSize(cumulative[70]), 95);
    EXPECT_EQ(Storage.readOpens - opens, 1) << "attempt " << attempt;
  }
}

// The lookup answers what a scan of every item answers, for every boundary, and reads at most one window.
TEST(BookMetadataCacheSizes, SpineIndexForSizeMatchesLinearScan) {
  for (const int spineCount : {100, 5000}) {
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    const std::vector<uint32_t> cumulative = buildBook(cacheDir, spineCount);
    BookMetadataCache scanned(cacheDir);
    BookMetadataCache cache(cacheDir);
    ASSERT_TRUE(scanned.load() && cache.load());
    std::vector<uint32_t> totals;
    for (int i = 0; i < spineCount; i++) totals.push_back(scanned.getCumulativeSize(i));
    const uint32_t bookSize = cumulative.back();
    std::vector<uint32_t> targets = {0, bookSize - 1, bookSize, bookSize + 1, 0};
    for (const uint32_t total : cumulative) targets.insert(targets.end(), {total - 1, total, total + 1});
    for (const uint32_t size : targets) {
      int expected = -1;
      for (int i = 0; i < spineCount && expected < 0; i++) {
        if (totals[i] >= size) expected = i;
      }
      const int opens = Storage.readOpens;
      EXPECT_EQ(cache.getSpineIndexForSize(size), expected) << spineCount << " items, size " << size;
      EXPECT_LE(Storage.readOpens - opens, 1) << spineCount << " items, size " << size;
    }
  }
}

namespace {

// Builds a book whose TOC lists `tocOrder` hrefs; returns the peak heap of the TOC pass.
size_t buildBookWithToc(const std::string& dir, const int spineCount, const std::vector<int>& tocOrder) {
  zipEntrySizes.clear();
  for (int i = 0; i < spineCount; i++) zipEntrySizes[chapterHref(i)] = chapterBytes(i);
  BookMetadataCache cache(dir);
  EXPECT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  for (int i = 0; i < spineCount; i++) cache.createSpineEntry(chapterHref(i));
  EXPECT_TRUE(cache.endContentOpfPass());
  heap::live = 0;
  heap::peak = 0;
  heap::counting = true;
  EXPECT_TRUE(cache.beginTocPass());
  for (const int i : tocOrder) cache.createTocEntry("Chapter " + std::to_string(i), chapterHref(i), "", 1);
  EXPECT_TRUE(cache.endTocPass());
  heap::counting = false;
  EXPECT_TRUE(cache.endWrite());
  EXPECT_TRUE(cache.buildBookBin("book.epub", {}));
  EXPECT_TRUE(cache.cleanupTmpFiles());
  return heap::peak;
}

void expectTocSpineIndexes(const std::string& dir, const int spineCount, const std::vector<int>& tocOrder) {
  BookMetadataCache cache(dir);
  ASSERT_TRUE(cache.load());
  ASSERT_EQ(cache.getTocCount(), static_cast<int>(tocOrder.size()));
  for (size_t i = 0; i < tocOrder.size(); i++) {
    const int expected = tocOrder[i] < spineCount ? tocOrder[i] : -1;
    EXPECT_EQ(cache.getTocEntry(static_cast<int>(i)).spineIndex, expected) << "toc " << i;
  }
}

}  // namespace

// A very large spine must not build a per-item href index: the pass holds its 4 KB write buffer.
TEST(BookMetadataCacheToc, LargeSpineTocPassHeapIsBounded) {
  std::vector<int> inOrder;
  for (int i = 0; i < 5000; i++) inOrder.push_back(i);
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  const size_t peak = buildBookWithToc(cacheDir, 5000, inOrder);
  EXPECT_LT(peak, 6u * 1024) << peak << " B";
  expectTocSpineIndexes(cacheDir, 5000, inOrder);
}

TEST(BookMetadataCacheToc, LargeSpineResolvesOutOfOrderAndMissingHrefs) {
  std::vector<int> order = {4999, 0, 2500, 2500, 7000, 2499, 3};
  for (int i = 4998; i >= 4000; i -= 113) order.push_back(i);
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  buildBookWithToc(cacheDir, 5000, order);
  expectTocSpineIndexes(cacheDir, 5000, order);
}

TEST(BookMetadataCacheToc, IndexedSpineResolvesOutOfOrderAndMissingHrefs) {
  const std::vector<int> order = {199, 0, 100, 100, 700, 99, 3};
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  buildBookWithToc(cacheDir, 200, order);
  expectTocSpineIndexes(cacheDir, 200, order);
}

// Several TOC entries point at anchors in one chapter; each repeat resolves to that chapter.
TEST(BookMetadataCacheToc, LargeSpineResolvesRepeatedHrefs) {
  std::vector<int> order;
  for (int i = 0; i < 2000; i++) {
    order.push_back(i);
    if (i % 3 == 0) order.push_back(i);
  }
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  buildBookWithToc(cacheDir, 2000, order);
  expectTocSpineIndexes(cacheDir, 2000, order);
}

TEST(BookMetadataCacheToc, ResolvesAtTheIndexLimit) {
  for (const int spineCount : {512, 513}) {
    std::vector<int> order = {spineCount - 1, 0, spineCount / 2, spineCount + 4, 1};
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    buildBookWithToc(cacheDir, spineCount, order);
    expectTocSpineIndexes(cacheDir, spineCount, order);
  }
}

// A nav title with soft hyphens (Calibre adds them to every HTML file) is stored without them.
TEST(BookMetadataCacheToc, TitleIsStoredWithoutSoftHyphens) {
  const ScopedTempDir tempDir;
  zipEntrySizes.clear();
  zipEntrySizes[chapterHref(0)] = 1000;
  BookMetadataCache cache(tempDir.path().string());
  ASSERT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  cache.createSpineEntry(chapterHref(0));
  ASSERT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  cache.createTocEntry(
      "\xC2\xAD"
      "Ca\xC2\xADp\xC3\xADtu\xC2\xADlo 1\xC2\xAD"
      // A soft hyphen between a letter and its combining mark must not stop them composing.
      " caf"
      "e\xC2\xAD\xCC\x81",
      chapterHref(0), "", 1);
  ASSERT_TRUE(cache.endTocPass() && cache.endWrite());
  ASSERT_TRUE(cache.buildBookBin("book.epub", {}));
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getTocEntry(0).title, "Cap\xC3\xADtulo 1 caf\xC3\xA9");
}

// A cached book with an empty table of contents has it read again: the parser that built the cache may have
// missed it. A read that completes ends the question; a failed one leaves it open, for at most
// BookMetadataCache::TOC_READ_TRIES failed tries; a cancelled one records nothing.
namespace {
bool needsReread(const std::string& dir) {
  BookMetadataCache cache(dir);
  return cache.load() && cache.tocNeedsReread();
}
void recordTocRead(const std::string& dir, const bool complete) {
  BookMetadataCache cache(dir);
  ASSERT_TRUE(cache.load());
  cache.recordTocRead(complete);
}
}  // namespace

TEST(BookMetadataCacheToc, CompletedReadWithoutTocEndsTheRereads) {
  const ScopedTempDir tempDir;
  const auto dir = tempDir.path().string();
  buildBookWithToc(dir, 3, {});
  EXPECT_TRUE(needsReread(dir));
  recordTocRead(dir, true);
  EXPECT_FALSE(needsReread(dir));
  // Not loaded: nothing is known about the contents.
  EXPECT_FALSE(BookMetadataCache(dir).tocNeedsReread());
}

TEST(BookMetadataCacheToc, FailedReadIsTriedAgainAndASuccessEndsIt) {
  const ScopedTempDir tempDir;
  const auto dir = tempDir.path().string();
  buildBookWithToc(dir, 3, {});
  recordTocRead(dir, false);
  EXPECT_TRUE(needsReread(dir));
  // The next try finds the contents: book.bin is built again with them.
  buildBookWithToc(dir, 3, {0, 1});
  EXPECT_FALSE(needsReread(dir));
}

TEST(BookMetadataCacheToc, FailedReadsStopAtTheLimit) {
  const ScopedTempDir tempDir;
  const auto dir = tempDir.path().string();
  buildBookWithToc(dir, 3, {});
  for (int i = 1; i < BookMetadataCache::TOC_READ_TRIES; i++) {
    recordTocRead(dir, false);
    EXPECT_TRUE(needsReread(dir)) << i;
  }
  recordTocRead(dir, false);
  EXPECT_FALSE(needsReread(dir));
  recordTocRead(dir, false);
  EXPECT_FALSE(needsReread(dir));
}

TEST(BookMetadataCacheToc, MarkerContentsAreReadSafely) {
  const ScopedTempDir tempDir;
  const auto dir = tempDir.path().string();
  buildBookWithToc(dir, 3, {});
  const auto marker = tempDir.path() / "toc_read";
  // Empty: no tries recorded.
  std::ofstream(marker, std::ios::binary).close();
  EXPECT_TRUE(needsReread(dir));
  // Out of range: no more tries.
  std::ofstream(marker, std::ios::binary) << static_cast<char>(200);
  EXPECT_FALSE(needsReread(dir));
  // A new book.bin counts again.
  BookMetadataCache(dir).clearTocReads();
  EXPECT_TRUE(needsReread(dir));
}

TEST(BookMetadataCacheToc, CancelledReadIsTriedAgain) {
  const ScopedTempDir tempDir;
  const auto dir = tempDir.path().string();
  buildBookWithToc(dir, 3, {});
  // A cancelled read records nothing (Epub::load()), so every later open tries again.
  for (int i = 0; i < BookMetadataCache::TOC_READ_TRIES + 1; i++) EXPECT_TRUE(needsReread(dir)) << i;
}

// The render task and the main loop read entries at the same time, through one shared file.
TEST(BookMetadataCacheEntries, TwoTasksReadSpineAndTocTogether) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  constexpr int spineCount = 64;
  buildBook(cacheDir, spineCount);
  BookMetadataCache cache(cacheDir);
  ASSERT_TRUE(cache.load());
  int wrongTitles = 0;
  int wrongHrefs = 0;
  std::thread tocReader([&] {
    for (int round = 0; round < 200; round++) {
      for (int i = 0; i < spineCount; i++) {
        if (cache.getTocEntry(i).title != "Chapter " + std::to_string(i)) wrongTitles++;
      }
    }
  });
  for (int round = 0; round < 200; round++) {
    for (int i = 0; i < spineCount; i++) {
      if (cache.getSpineEntry(i).href != chapterHref(i)) wrongHrefs++;
    }
  }
  tocReader.join();
  EXPECT_EQ(wrongTitles, 0);
  EXPECT_EQ(wrongHrefs, 0);
}

namespace {
// Parses a nav document into a one-chapter book and returns its TOC titles and hrefs.
std::vector<std::string> navToc(const std::string& nav) {
  const ScopedTempDir tempDir;
  zipEntrySizes.clear();
  zipEntrySizes[chapterHref(0)] = 1000;
  BookMetadataCache cache(tempDir.path().string());
  EXPECT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  cache.createSpineEntry(chapterHref(0));
  EXPECT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  const std::string base = "OEBPS/";
  TocNavParser parser(base, nav.size(), &cache);
  EXPECT_TRUE(parser.setup());
  EXPECT_EQ(parser.write(reinterpret_cast<const uint8_t*>(nav.data()), nav.size()), nav.size());
  EXPECT_TRUE(cache.endTocPass() && cache.endWrite());
  EXPECT_TRUE(cache.buildBookBin("book.epub", {}));
  EXPECT_TRUE(cache.load());
  std::vector<std::string> out;
  for (int i = 0; i < cache.getTocCount(); i++) {
    const auto entry = cache.getTocEntry(i);
    out.push_back(entry.title + "@" + entry.href + "#" + entry.anchor);
  }
  return out;
}
}  // namespace

// Attribute names in a nav document are read in any case, as in chapters.
TEST(TocNavParser, ReadsAttributeNamesInAnyCase) {
  const std::string expected = "One@" + chapterHref(0) + "#a";
  for (const char* nav : {"<nav epub:type=\"toc\"><ol><li><a href=\"Text/chapter0.xhtml#a\">One</a></li></ol></nav>",
                          "<nav EPUB:TYPE=\"toc\"><ol><li><a HREF=\"Text/chapter0.xhtml#a\">One</a></li></ol></nav>",
                          "<nav epub:Type=\"toc\"><ol><li><a Href=\"Text/chapter0.xhtml#a\">One</a></li></ol></nav>"}) {
    const std::string doc = std::string("<html><body>") + nav + "</body></html>";
    EXPECT_EQ(navToc(doc), std::vector<std::string>{expected}) << nav;
  }
}
