#include <Epub.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "MappedInputManager.h"
#include "ReaderImageWarm.h"
#include "RenderYield.h"

namespace {

using Names = std::vector<std::string>;
constexpr int SPINE = 3;

class ReaderImageWarmTest : public testing::Test {
 protected:
  void SetUp() override {
    fake = {};
    section.pageCount = 12;
    vertical.pageCount = 12;
    yield.renderStarted();
  }
  // One render tail: the pictures it tried to decode.
  Names run(const int page, const bool forward = true, const bool isVertical = false) {
    section.currentPage = page;
    vertical.currentPage = page;
    fake.warmed.clear();
    const auto spec = [] { return ReaderRenderSpec{}; };
    const auto refinePending = [this] { return refine; };
    const auto redraw = [this] { ++redraws; };
    const CallRef<ReaderRenderSpec> specRef(spec);
    const CallRef<bool> refineRef(refinePending);
    const CallRef<void> redrawRef(redraw);
    warm.run({.epub = epub,
              .spine = SPINE,
              .section = &section,
              .verticalSection = &vertical,
              .vertical = isVertical,
              .viewportWidth = 480,
              .viewportHeight = 800,
              .fontId = 1,
              .rotatedReserve = 0,
              .forward = forward,
              .spec = specRef,
              .refinePending = refineRef,
              .redraw = redrawRef},
             yield);
    return fake.warmed;
  }

  GfxRenderer renderer;
  MappedInputManager input;
  RenderYield yield{input};
  ReaderImageWarm warm{renderer};
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  Section section{epub, SPINE, renderer};
  VerticalSection vertical{epub, SPINE, renderer};
  bool refine = false;
  int redraws = 0;
};

TEST_F(ReaderImageWarmTest, TheNextPagesComeFirstThenTheOneBehindThenTheRest) {
  EXPECT_EQ(run(2), (Names{"3/3", "3/4", "3/5", "3/6", "3/7", "3/8", "3/9", "3/10", "3/1", "3/0", "3/2", "3/11"}));
  EXPECT_TRUE(run(3).empty());
  EXPECT_TRUE(warm.workingAhead());
  warm.renderStarted();
  EXPECT_FALSE(warm.workingAhead());
}

TEST_F(ReaderImageWarmTest, ATurnBackGoesTheOtherWay) {
  EXPECT_EQ(run(2, /*forward=*/false),
            (Names{"3/1", "3/0", "3/3", "3/2", "3/4", "3/5", "3/6", "3/7", "3/8", "3/9", "3/10", "3/11"}));
}

TEST_F(ReaderImageWarmTest, NearTheEndTheNextChapterFollows) {
  section.pageCount = 3;
  fake.pagesOnCard[SPINE + 1] = 20;
  fake.pagesOnCard[SPINE - 1] = 2;
  EXPECT_EQ(run(1), (Names{"3/2", "3/0", "3/1", "4/0", "4/1", "4/2", "4/3", "4/4", "4/5", "4/6"}));
  EXPECT_EQ(run(1, /*forward=*/false), (Names{"2/1", "2/0"}));
}

TEST_F(ReaderImageWarmTest, InputStopsARunAndTheNextOneGoesOn) {
  fake.onWarm = [this] {
    if (fake.warmed.back() == "3/11") yield.inputArrived();
  };
  EXPECT_EQ(run(2).back(), "3/11");
  EXPECT_TRUE(run(2).empty());  // counted from the start of the render: that press still stops it
  yield.renderStarted();
  fake.onWarm = nullptr;
  EXPECT_EQ(run(2), (Names{"3/11"}));
}

TEST_F(ReaderImageWarmTest, NothingStartsWhileATurnWaits) {
  fake.buttonDown = true;
  EXPECT_TRUE(run(2).empty());
  fake.buttonDown = false;
  fake.queuedRenders = 1;
  EXPECT_TRUE(run(2).empty());
  EXPECT_FALSE(warm.workingAhead());
}

TEST_F(ReaderImageWarmTest, AGrayRefineGoesBeforeTheRestOfTheChapter) {
  refine = true;
  EXPECT_EQ(run(2).size(), 9u);
  refine = false;
  EXPECT_EQ(run(2), (Names{"3/0", "3/2", "3/11"}));
  // The next chapter's pictures do not wait for it.
  fake.cached.clear();
  section.pageCount = 3;
  fake.pagesOnCard[SPINE + 1] = 1;
  refine = true;
  EXPECT_EQ(run(1), (Names{"3/2", "3/0", "4/0"}));
}

TEST_F(ReaderImageWarmTest, ABrokenPictureIsTriedOnce) {
  fake.broken = {"3/4"};
  EXPECT_EQ(run(2).size(), 12u);
  EXPECT_TRUE(run(2).empty());
}

TEST_F(ReaderImageWarmTest, ADeferredPictureRedrawsThePageOnce) {
  fake.deferred = true;
  EXPECT_EQ(run(2), (Names{"3/2"}));
  EXPECT_EQ(redraws, 1);
  EXPECT_FALSE(warm.workingAhead());
  fake.cached.clear();  // the render rejects the decoded picture and defers it again
  fake.deferred = true;
  EXPECT_EQ(run(2), (Names{"3/2"}));
  EXPECT_EQ(redraws, 1);
}

TEST_F(ReaderImageWarmTest, ALentFramebufferIsPutBack) {
  fake.needsLoan = true;
  section.pageCount = 2;
  EXPECT_EQ(run(0), (Names{"3/1", "3/0"}));
  EXPECT_EQ(fake.loans, 2);
  EXPECT_FALSE(renderer.frameBufferContentsStale());
  EXPECT_EQ(redraws, 0);
}

TEST_F(ReaderImageWarmTest, WithoutAStashTheFramebufferIsNotLent) {
  fake.needsLoan = true;
  fake.stashWorks = false;
  EXPECT_TRUE(run(2).empty());
  EXPECT_EQ(fake.loans, 0);
}

TEST_F(ReaderImageWarmTest, AFramebufferThatCannotBePutBackIsDrawnAgain) {
  fake.needsLoan = true;
  section.pageCount = 2;
  fake.onWarm = [] { fake.stashWorks = false; };
  run(0);
  EXPECT_EQ(redraws, 1);
  EXPECT_TRUE(renderer.frameBufferContentsStale());
}

TEST_F(ReaderImageWarmTest, ALowHeapLeavesThePagesForALaterRun) {
  fake.maxAlloc = 20 * 1024;  // enough only for a decoder in the framebuffer
  EXPECT_TRUE(run(2).empty());
  fake.maxAlloc = 1 << 20;
  EXPECT_EQ(run(2).size(), 12u);
}

TEST_F(ReaderImageWarmTest, VerticalPicturePagesAreWarmedToo) {
  vertical.imagePage = 5;
  EXPECT_EQ(run(2, /*forward=*/true, /*isVertical=*/true), (Names{"3/5"}));
}

}  // namespace
