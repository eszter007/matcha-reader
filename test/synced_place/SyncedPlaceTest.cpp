#include <Epub.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <memory>

#include "ProgressMapper.h"
#include "SyncedPlace.h"
#include "util/SyncedPosition.h"

namespace {

using ProgressFile::SavedSpot;

CrossPointPosition at(const int spine, const int page = 0, const int pages = 0) {
  CrossPointPosition position{};
  position.spineIndex = spine;
  position.pageNumber = page;
  position.totalPages = pages;
  return position;
}
CrossPointPosition atOffset(const int spine, const uint32_t offset) {
  CrossPointPosition position = at(spine);
  position.hasVisibleTextOffset = true;
  position.visibleTextOffset = offset;
  return position;
}

class SyncedPlaceTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    syncedPosition::offered = true;
    syncedPosition::position = {"/body/p[3]", 0.42f};
  }
  // progress.bin as the reader writes it.
  static void save(const uint8_t spine, const uint8_t page, const uint8_t pages) {
    const char bytes[] = {
        static_cast<char>(spine), 0, static_cast<char>(page), 0, static_cast<char>(pages), 0, 1, 0, 30};
    fake::add("/cache/progress.bin", std::string(bytes, sizeof(bytes)));
  }
  static SavedSpot saved() { return ProgressFile::readSavedSpot("/cache"); }

  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  GfxRenderer renderer;
  CrossPointPosition out{};
  int percent = -1;
};

TEST(ProgressFileTest, AFailedSaveKeepsTheOldPosition) {
  const uint8_t first[] = {1, 0, 2, 0, 9, 0, 1, 0, 30};
  const uint8_t second[] = {3, 0, 4, 0, 9, 0, 1, 0, 40};
  for (const bool close : {false, true}) {
    fake::reset();
    ASSERT_TRUE(ProgressFile::writeAtomic("/cache", first, sizeof(first)));
    (close ? fake::failClosePath : fake::failWritePath) = "/cache/progress.bin.tmp";
    EXPECT_FALSE(ProgressFile::writeAtomic("/cache", second, sizeof(second)));
    EXPECT_EQ(ProgressFile::readSavedSpot("/cache").spine, 1);
    EXPECT_FALSE(Storage.exists("/cache/progress.bin.tmp"));
    fake::failClosePath.clear();
    fake::failWritePath.clear();
    EXPECT_TRUE(ProgressFile::writeAtomic("/cache", second, sizeof(second)));
    EXPECT_EQ(ProgressFile::readSavedSpot("/cache").spine, 3);
  }
  fake::reset();
}

TEST(SyncedPlaceAheadTest, ChapterThenOffsetThenShareOfThePages) {
  SavedSpot spot;
  spot.valid = true;
  spot.spine = 2;
  spot.page = 5;
  spot.pageCount = 10;
  EXPECT_TRUE(syncedplace::aheadOf(at(3), spot));
  EXPECT_FALSE(syncedplace::aheadOf(at(1, 9, 10), spot));
  EXPECT_TRUE(syncedplace::aheadOf(at(2, 11, 20), spot));  // 55 % past 50 %
  EXPECT_FALSE(syncedplace::aheadOf(at(2, 10, 20), spot));
  EXPECT_FALSE(syncedplace::aheadOf(at(2, 9, 20), spot));
  spot.hasOffset = true;
  spot.offset = 700;
  EXPECT_TRUE(syncedplace::aheadOf(atOffset(2, 701), spot));
  EXPECT_FALSE(syncedplace::aheadOf(atOffset(2, 700), spot));
}

TEST(SyncedPlaceAheadTest, WhatCannotBeComparedIsNotAhead) {
  SavedSpot spot;
  spot.spine = 2;
  EXPECT_FALSE(syncedplace::aheadOf(at(2, 9, 10), spot));  // no page count saved
  spot.pageCount = 10;
  EXPECT_FALSE(syncedplace::aheadOf(at(2, 9, 1), spot));
  EXPECT_FALSE(syncedplace::aheadOf(atOffset(2, 700), spot));  // no offset saved
}

TEST_F(SyncedPlaceTest, MapsUnderTheRenderLockWithTheFramebufferLent) {
  ProgressMapper::mapped = at(2, 5, 10);
  EXPECT_TRUE(syncedplace::map(epub, renderer, out, percent));
  EXPECT_TRUE(ProgressMapper::ranLockedAndLent);
  EXPECT_EQ(RenderLock::held, 0);
  EXPECT_EQ(out.spineIndex, 2);
  EXPECT_EQ(percent, 45);  // 300 bytes before the chapter and half of its 300
}

TEST_F(SyncedPlaceTest, AChapterNotLaidOutTakesTheServersPercent) {
  ProgressMapper::mapped = atOffset(2, 700);
  EXPECT_TRUE(syncedplace::map(epub, renderer, out, percent));
  EXPECT_EQ(percent, 42);
}

TEST_F(SyncedPlaceTest, APlaceReadPastHereIsDismissed) {
  save(3, 0, 10);
  ProgressMapper::mapped = at(2, 5, 10);
  EXPECT_FALSE(syncedplace::map(epub, renderer, out, percent));
  EXPECT_FALSE(syncedPosition::offered);
}

TEST_F(SyncedPlaceTest, WriteMovesTheBookAndKeepsItsChoices) {
  save(1, 5, 10);
  ProgressMapper::mapped = atOffset(2, 700);
  EXPECT_TRUE(syncedplace::write(epub, renderer));
  const SavedSpot spot = saved();
  EXPECT_EQ(spot.spine, 2);
  EXPECT_EQ(spot.pageCount, 0);
  EXPECT_TRUE(spot.hasOffset);
  EXPECT_EQ(spot.offset, 700u);
  EXPECT_EQ(spot.vertical, 1);
  EXPECT_EQ(spot.furigana, 0);
  EXPECT_FALSE(syncedPosition::offered);
}

TEST_F(SyncedPlaceTest, AnUnreadableSavedPlaceIsNotReplaced) {
  fake::add("/cache/progress.bin", "x");
  ProgressMapper::mapped = at(2, 5, 10);
  EXPECT_FALSE(syncedplace::map(epub, renderer, out, percent));
  EXPECT_FALSE(syncedplace::write(epub, renderer));
  EXPECT_TRUE(syncedPosition::offered);
  HalFile file;
  ASSERT_TRUE(Storage.openFileForRead("TEST", "/cache/progress.bin", file));
  EXPECT_EQ(file.size(), 1u);
}

TEST_F(SyncedPlaceTest, AFailedWriteKeepsTheOffer) {
  ProgressMapper::mapped = at(2, 5, 10);
  fake::failWrite = 0;
  EXPECT_FALSE(syncedplace::write(epub, renderer));
  EXPECT_TRUE(syncedPosition::offered);
}

TEST_F(SyncedPlaceTest, NothingToMapWithoutAPositionOrABook) {
  syncedPosition::offered = false;
  EXPECT_FALSE(syncedplace::map(epub, renderer, out, percent));
  syncedPosition::offered = true;
  epub.reset();
  EXPECT_FALSE(syncedplace::write(epub, renderer));
}

}  // namespace
