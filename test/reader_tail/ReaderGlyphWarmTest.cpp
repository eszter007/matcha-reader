#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "ReaderGlyphWarm.h"

namespace {

constexpr int FONT = 1;
constexpr int SPINE = 3;

class ReaderGlyphWarmTest : public testing::Test {
 protected:
  void SetUp() override {
    fake = {};
    chapter.pageCount = 10;
    vertical.pageCount = 10;
    chapter.currentPage = 4;
  }
  void idle() {
    const auto noInput = [this] { return input; };
    warm.stepIdle(chapter, SPINE, FONT, /*skipRuby=*/false, /*lastRenderMs=*/fake.now - 1000, CallRef<bool>(noInput));
  }
  void warmBoth() {
    warm.warmNeighbour(chapter, 5, FONT, 0, 0, false);
    warm.warmNeighbour(vertical, 5, FONT);
    ASSERT_TRUE(warm.horizontalWarm(5) && warm.verticalWarm(5));
  }

  GfxRenderer renderer;
  ReaderGlyphWarm warm{renderer};
  std::shared_ptr<Epub> epub;
  Section chapter{epub, SPINE, renderer};
  VerticalSection vertical{epub, SPINE, renderer};
  bool input = false;
};

TEST_F(ReaderGlyphWarmTest, NoPageIsWarmAtFirst) {
  EXPECT_FALSE(warm.horizontalWarm(0));
  EXPECT_FALSE(warm.verticalWarm(0));
}

TEST_F(ReaderGlyphWarmTest, EmptyingTheFontCacheForgetsEveryPage) {
  const auto forgets = [this](const auto& release) {
    warmBoth();
    release();
    EXPECT_FALSE(warm.horizontalWarm(5));
    EXPECT_FALSE(warm.verticalWarm(5));
  };
  forgets([this] { warm.releaseAll(); });
  EXPECT_EQ(fake.allReleased, 1);
  forgets([this] { warm.releaseRenderMemory(); });
  EXPECT_EQ(fake.renderReleased, 1);
  forgets([this] { warm.forgetPages(); });
  forgets([this] {
    fake.maxAlloc = 10 * 1024;
    warm.releaseIfHeapLow();
    fake.maxAlloc = 1 << 20;
  });
}

TEST_F(ReaderGlyphWarmTest, AnOpenedChapterHasNoWarmPage) {
  warmBoth();
  warm.openedHorizontal();
  EXPECT_FALSE(warm.horizontalWarm(5));
  warm.openedVertical();
  EXPECT_FALSE(warm.verticalWarm(5));
  warmBoth();
  warm.horizontalPageDrawn();
  EXPECT_FALSE(warm.horizontalWarm(5));
}

TEST_F(ReaderGlyphWarmTest, LoadingAPageTakesTheWarmOnesPlace) {
  warm.warmNeighbour(vertical, 5, FONT);
  EXPECT_TRUE(warm.load(*vertical.getPage(7), FONT));
  EXPECT_FALSE(warm.verticalWarm(5));
  EXPECT_TRUE(warm.warm(*vertical.getPage(7), 7, FONT));
  EXPECT_TRUE(warm.verticalWarm(7));
}

TEST_F(ReaderGlyphWarmTest, ARefusedLoadLeavesTheCacheAndItsPage) {
  warm.warmNeighbour(vertical, 5, FONT);
  const int cleared = fake.cacheCleared;
  fake.maxAlloc = 12 * 1024 - 1;
  EXPECT_FALSE(warm.warm(*vertical.getPage(7), 7, FONT));
  EXPECT_EQ(fake.cacheCleared, cleared);
  EXPECT_TRUE(warm.verticalWarm(5));
}

TEST_F(ReaderGlyphWarmTest, APausedBuildNeedsMoreHeapLeft) {
  fake.maxAlloc = 15 * 1024;
  EXPECT_TRUE(warm.load(*vertical.getPage(1), FONT));
  warm.setBuildPaused(true);
  EXPECT_FALSE(warm.load(*vertical.getPage(1), FONT));
  fake.maxAlloc = 20 * 1024;
  EXPECT_TRUE(warm.load(*vertical.getPage(1), FONT));
}

TEST_F(ReaderGlyphWarmTest, OnlyTheStylesOnThePageAreLoaded) {
  VerticalPage page;
  page.glyphs = {{.style = 0}, {.style = 2}, {.style = 0}};
  warm.load(page, FONT);
  EXPECT_EQ(fake.stylesLoaded, (std::vector<int>{1, 4}));
}

TEST_F(ReaderGlyphWarmTest, FitsBesideABuildByStylesAndGlyphs) {
  VerticalPage page;
  page.glyphs.assign(32, {});  // 4 KB for the style and 4 KB for the glyphs, on top of 28 KB
  fake.freeHeap = 36 * 1024;
  fake.maxAlloc = 16 * 1024;
  EXPECT_TRUE(ReaderGlyphWarm::fitsBesideBuild(page));
  fake.freeHeap -= 1;
  EXPECT_FALSE(ReaderGlyphWarm::fitsBesideBuild(page));
  fake.freeHeap += 1;
  fake.maxAlloc -= 1;
  EXPECT_FALSE(ReaderGlyphWarm::fitsBesideBuild(page));
  fake.psram = true;
  EXPECT_TRUE(ReaderGlyphWarm::fitsBesideBuild(page));
}

TEST_F(ReaderGlyphWarmTest, ALowHeapReleasesOnlyOnEvidence) {
  fake.maxAlloc = 30 * 1024;
  warm.releaseIfHeapLow();  // the first render after opening the book
  EXPECT_EQ(fake.allReleased, 1);
  warm.releaseIfHeapLow();
  EXPECT_EQ(fake.allReleased, 1);
  fake.starvedGlyphs = 3;
  warm.releaseIfHeapLow();
  EXPECT_EQ(fake.allReleased, 2);
  warm.releaseIfHeapLow();
  EXPECT_EQ(fake.allReleased, 2);
  fake.maxAlloc = 11 * 1024;  // a page's glyphs no longer load in one go
  warm.releaseIfHeapLow();
  EXPECT_EQ(fake.allReleased, 3);
  fake.maxAlloc = 40 * 1024;
  fake.starvedGlyphs = 9;
  warm.releaseIfHeapLow();
  EXPECT_EQ(fake.allReleased, 3);
}

TEST_F(ReaderGlyphWarmTest, ARedrawOfTheSameVerticalPageIsNoNewPage) {
  EXPECT_FALSE(warm.verticalPageChanged());
  warm.drawingVertical(4);
  EXPECT_TRUE(warm.verticalPageChanged());
  warm.drawingVertical(4);
  EXPECT_FALSE(warm.verticalPageChanged());
  warm.openedVertical();
  EXPECT_TRUE(warm.verticalPageChanged());
  EXPECT_EQ(warm.lastDrawnVertical(), 4);
}

TEST_F(ReaderGlyphWarmTest, NeighboursThatCannotBeWarmed) {
  warm.warmNeighbour(chapter, 10, FONT, 0, 0, false);
  warm.warmNeighbour(chapter, -1, FONT, 0, 0, false);
  fake.maxAlloc = 32 * 1024 - 1;
  warm.warmNeighbour(chapter, 5, FONT, 0, 0, false);
  EXPECT_TRUE(fake.scanned.empty());
  EXPECT_FALSE(warm.horizontalWarm(5));
  fake.maxAlloc = 1 << 20;
  warm.warmNeighbour(vertical, 5, FONT);
  vertical.imagePage = 6;
  warm.warmNeighbour(vertical, 6, FONT);
  EXPECT_FALSE(warm.verticalWarm(5) || warm.verticalWarm(6));
}

TEST_F(ReaderGlyphWarmTest, IdleStepsLookAheadInTheReadingDirection) {
  fake.lookahead = 3;
  for (int i = 0; i < 5; i++) idle();
  EXPECT_EQ(fake.scanned, (std::vector<int>{5, 6, 7}));
  fake.scanned.clear();
  chapter.currentPage = 3;  // a turn back
  for (int i = 0; i < 5; i++) idle();
  EXPECT_EQ(fake.scanned, (std::vector<int>{2, 1, 0}));
  fake.scanned.clear();
  warm.openedHorizontal();  // the same place in a chapter laid out again
  idle();
  EXPECT_EQ(fake.scanned, (std::vector<int>{2}));
}

TEST_F(ReaderGlyphWarmTest, IdleStepsStopWhenTheCacheIsFullOrThePagesEnd) {
  fake.lookahead = 3;
  fake.cacheHasRoom = false;
  idle();
  idle();
  EXPECT_EQ(fake.scanned, (std::vector<int>{5}));
  fake.cacheHasRoom = true;
  fake.scanned.clear();
  chapter.currentPage = 8;
  for (int i = 0; i < 4; i++) idle();
  EXPECT_EQ(fake.scanned, (std::vector<int>{9}));
}

TEST_F(ReaderGlyphWarmTest, AnIdleStepWaitsForInputAndForAnSdFont) {
  input = true;
  idle();
  EXPECT_TRUE(fake.scanned.empty());
  const auto noInput = [] { return false; };
  warm.stepIdle(chapter, SPINE, FONT, false, fake.now - 400, CallRef<bool>(noInput));
  EXPECT_TRUE(fake.scanned.empty());
  warm.stepIdle(chapter, SPINE, FONT, false, fake.now - 401, CallRef<bool>(noInput));
  EXPECT_EQ(fake.scanned, (std::vector<int>{5}));
}

TEST_F(ReaderGlyphWarmTest, AnSdFontKeepsThePageWarmedAfterTheRender) {
  warm.warmNeighbour(chapter, 5, FONT, 0, 0, false);
  fake.scanned.clear();
  idle();
  EXPECT_TRUE(fake.scanned.empty());
  EXPECT_TRUE(warm.horizontalWarm(5));
}

}  // namespace
