#include <Epub.h>
#include <Epub/ReaderRenderSpec.h>
#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <vector>

#include "BookCharCounts.h"
#include "BookPageTotals.h"

class GfxRenderer {};

namespace {
std::map<int, uint32_t> storedChars;
}

uint32_t BookCharCounts::get(const int spine) const {
  const auto it = storedChars.find(spine);
  return it == storedChars.end() ? UNKNOWN : it->second;
}

namespace {

using Key = BookPageTotals::Key;

class BookPageTotalsTest : public testing::Test {
 protected:
  void SetUp() override {
    fake = {};
    storedChars.clear();
    // Five files; files 1 to 3 are one ToC chapter.
    fake.bytes = {100, 200, 100, 100, 500};
    fake.toc = {0, 1, 1, 1, 2};
  }

  void update(const Key& key, const uint32_t liveChars = 0) {
    const auto spec = [this] {
      specs++;
      return ReaderRenderSpec{};
    };
    totals.update(key, {epub, renderer, counted, liveChars, CallRef<ReaderRenderSpec>(spec)});
  }

  static Key at(const int spine, const int pages) { return {spine, pages, pages, false, false, false}; }

  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  GfxRenderer renderer;
  BookCharCounts counted;
  BookPageTotals totals;
  int specs = 0;
};

TEST_F(BookPageTotalsTest, EstimatesFilesWithoutACacheFromTheirBytes) {
  update(at(1, 20));  // 200 bytes = 20 pages
  ASSERT_TRUE(totals.known());
  // 10 + 20 + 10 + 10 + 50 pages in the book.
  EXPECT_FLOAT_EQ(totals.bookPercent(5), 15.0f);
  EXPECT_EQ(totals.bookPageFor(4, 1), 51);
  // The chapter runs from file 1 to file 3.
  EXPECT_EQ(totals.chapterPage(5), 5);
  EXPECT_EQ(totals.chapterPages(5), 40);
  EXPECT_FLOAT_EQ(totals.chapterEnd(), 0.5f);
}

TEST_F(BookPageTotalsTest, CountsTheChapterPagesBeforeTheFile) {
  fake.horizontal = {{1, {30, 0, true}}};
  update(at(2, 5));
  EXPECT_EQ(totals.chapterPage(2), 32);
  // 30 + 5 real, and file 3 at 35 pages per 300 bytes.
  EXPECT_EQ(totals.chapterPages(2), 47);
  EXPECT_EQ(totals.chapterPages(60), 90);  // never below the page itself
}

TEST_F(BookPageTotalsTest, AFileWithItsOwnChapterKeepsItsOwnNumbers) {
  update(at(4, 12));
  EXPECT_EQ(totals.chapterPage(3), 3);
  EXPECT_EQ(totals.chapterPages(3), 12);
  EXPECT_FLOAT_EQ(totals.chapterEnd(), 1.0f);
  fake.toc = {-1, -1, 0, 0, 0};
  update(at(1, 7));
  EXPECT_EQ(totals.chapterPages(1), 7);
  EXPECT_FLOAT_EQ(totals.chapterEnd(), 0.3f);
}

TEST_F(BookPageTotalsTest, ProbesEachCacheOnceAfterOneListing) {
  fake.horizontal = {{0, {4, 0, true}}, {2, {9, 0, false}}, {3, {6, 0, true}}};
  fake.extraFiles = {"4.tmp", "x.bin", "17.bin"};
  update(at(1, 20));
  EXPECT_EQ(fake.probes, (std::vector<int>{0, 2, 3}));
  EXPECT_EQ(fake.listings, 1);
  EXPECT_EQ(specs, 3);
  // The next page: all answers are remembered, the stale cache of file 2 too.
  update(at(1, 21));
  EXPECT_EQ(fake.probes.size(), 3u);
  EXPECT_EQ(fake.listings, 1);
  EXPECT_EQ(specs, 3);
}

TEST_F(BookPageTotalsTest, AFolderThatCannotBeListedIsAskedAgain) {
  fake.horizontal = {{0, {4, 0, true}}};
  fake.folderOpens = false;
  update(at(1, 20));
  EXPECT_TRUE(fake.probes.empty());
  fake.folderOpens = true;
  update(at(1, 21));
  EXPECT_EQ(fake.probes, (std::vector<int>{0}));
  EXPECT_EQ(totals.bookPageFor(1, 1), 5);
}

// A listing that ends early (no heap for the next entry) does not mark the files it missed as without a cache.
TEST_F(BookPageTotalsTest, AListingCutShortIsAskedAgain) {
  fake.horizontal = {{0, {4, 0, true}}};
  fake.listingCutAfter = 0;
  update(at(1, 20));
  EXPECT_TRUE(fake.probes.empty());
  fake.listingCutAfter = -1;
  update(at(1, 21));
  EXPECT_EQ(fake.probes, (std::vector<int>{0}));
  EXPECT_EQ(totals.bookPageFor(1, 1), 5);
}

TEST_F(BookPageTotalsTest, AMissingFolderIsAnAnswer) {
  fake.folderExists = false;
  update(at(1, 20));
  fake.folderExists = true;
  fake.horizontal = {{0, {4, 0, true}}};
  update(at(1, 21));
  EXPECT_TRUE(fake.probes.empty());
}

TEST_F(BookPageTotalsTest, ReadsNothingWhileABuildHoldsTheCard) {
  fake.horizontal = {{0, {4, 0, true}}};
  Key key = at(1, 20);
  key.building = true;
  update(key);
  EXPECT_EQ(fake.listings, 0);
  EXPECT_EQ(totals.bookPageFor(1, 1), 11);  // estimated
  key.building = false;
  EXPECT_FALSE(totals.upToDate(key));
  update(key);
  EXPECT_EQ(totals.bookPageFor(1, 1), 5);  // real
}

TEST_F(BookPageTotalsTest, AModeSwitchForgetsTheOtherModesPages) {
  fake.horizontal = {{0, {4, 0, true}}};
  fake.vertical = {{0, {8, 0, true}}};
  update(at(1, 20));
  EXPECT_EQ(totals.bookPageFor(1, 1), 5);
  Key key = at(1, 20);
  key.vertical = true;
  update(key);
  EXPECT_EQ(totals.bookPageFor(1, 1), 9);
  EXPECT_EQ(fake.listings, 2);
}

TEST_F(BookPageTotalsTest, WithoutAnyRealCountNothingIsKnown) {
  update(at(1, 0));
  EXPECT_FALSE(totals.known());
  EXPECT_EQ(totals.bookPageFor(3, 2), 0);
  EXPECT_FLOAT_EQ(totals.percentForPage(1, 0, 10), -1.0f);
  EXPECT_EQ(totals.chapterPages(1), 1);
  EXPECT_FLOAT_EQ(totals.chapterEnd(), 0.4f - 0.1f);
}

TEST_F(BookPageTotalsTest, WithoutABookOnlyTheLivePagesCount) {
  epub.reset();
  update(at(0, 6));
  EXPECT_FALSE(totals.known());
  EXPECT_EQ(totals.chapterPages(1), 6);
  EXPECT_FLOAT_EQ(totals.chapterEnd(), 1.0f);
}

TEST_F(BookPageTotalsTest, UpToDateNeedsEveryPartOfTheKey) {
  EXPECT_FALSE(totals.upToDate(at(1, 20)));
  update(at(1, 20));
  EXPECT_TRUE(totals.upToDate(at(1, 20)));
  for (const Key& other :
       {Key{2, 20, 20, false, false, false}, Key{1, 19, 20, false, false, false}, Key{1, 20, 21, false, false, false},
        Key{1, 20, 20, true, false, false}, Key{1, 20, 20, false, true, false}, Key{1, 20, 20, false, false, true}}) {
    EXPECT_FALSE(totals.upToDate(other));
  }
}

TEST_F(BookPageTotalsTest, PercentForPageScalesToTheFilesPages) {
  update(at(1, 20));
  EXPECT_FLOAT_EQ(totals.percentForPage(1, 9, 20), 20.0f);
  EXPECT_FLOAT_EQ(totals.percentForPage(1, 4, 10), 20.0f);   // half the file under another layout
  EXPECT_FLOAT_EQ(totals.percentForPage(1, 50, 10), 30.0f);  // past the end: its last page
  EXPECT_FLOAT_EQ(totals.percentForPage(5, 0, 10), -1.0f);
  EXPECT_FLOAT_EQ(totals.percentForPage(1, 0, 0), -1.0f);
  EXPECT_FLOAT_EQ(totals.percentOfBookPage(25), 25.0f);
}

TEST_F(BookPageTotalsTest, FindsThePlaceOfAPercent) {
  update(at(1, 20));
  const auto expectPlace = [this](const int percent, const int spine, const float fraction) {
    const auto place = totals.placeAtPercent(percent);
    EXPECT_EQ(place.spine, spine) << percent;
    EXPECT_FLOAT_EQ(place.fraction, fraction) << percent;
  };
  expectPlace(0, 0, 0.0f);
  expectPlace(10, 0, 0.9f);
  expectPlace(11, 1, 0.0f);
  expectPlace(30, 1, 0.95f);
  expectPlace(100, 4, 0.98f);
}

TEST_F(BookPageTotalsTest, AddsUpCharactersAndScalesTheUnknownFiles) {
  fake.horizontal = {{2, {10, 60, true}}};
  storedChars = {{0, 50}};
  Key key = at(1, 20);
  key.wantChars = true;
  update(key, 140);
  const auto& chars = totals.chars();
  ASSERT_TRUE(chars.valid);
  // Known: 50 + 140 + 60 characters in 400 bytes, so 63 for file 3 and 313 for file 4.
  EXPECT_EQ(chars.chapterBefore, 0u);
  EXPECT_EQ(chars.chapterTotal, 263u);
  EXPECT_EQ(chars.bookBefore, 50u);
  EXPECT_EQ(chars.bookTotal, 625u);
  EXPECT_TRUE(chars.chapterEstimated);
  EXPECT_TRUE(chars.bookEstimated);
  // Every file counted: exact.
  storedChars = {{0, 50}, {3, 70}, {4, 400}};
  update(key, 140);
  EXPECT_EQ(totals.chars().bookTotal, 720u);
  EXPECT_FALSE(totals.chars().bookEstimated);
}

TEST_F(BookPageTotalsTest, NoCharactersBeforeTheFileOnScreenIsCounted) {
  storedChars = {{0, 50}, {1, 140}};
  Key key = at(1, 20);
  key.wantChars = true;
  update(key);
  EXPECT_FALSE(totals.chars().valid);
}

TEST_F(BookPageTotalsTest, AskingForCharactersProbesTheCachesAgain) {
  fake.horizontal = {{0, {4, 33, true}}};
  update(at(1, 20));
  Key key = at(1, 20);
  key.wantChars = true;
  update(key, 100);
  EXPECT_EQ(fake.probes, (std::vector<int>{0, 0}));
  EXPECT_EQ(totals.chars().bookBefore, 33u);
}

}  // namespace
