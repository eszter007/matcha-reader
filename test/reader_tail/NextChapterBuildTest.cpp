#include <Epub.h>
#include <Epub/ReaderRenderSpec.h>
#include <Epub/VerticalSection.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "MappedInputManager.h"
#include "NextChapterBuild.h"
#include "ReaderGlyphWarm.h"
#include "RenderYield.h"

namespace {

using Chapters = std::vector<int>;
constexpr int SPINE = 2;
constexpr int PAGES = 20;

// Both reading directions follow the same rules.
class NextChapterBuildTest : public testing::TestWithParam<bool> {
 protected:
  void SetUp() override { fake = {}; }
  // One render tail on a page: the chapters it started to build.
  Chapters run(const int page = PAGES - 1, const int spine = SPINE) {
    fake.built.clear();
    const auto spec = [] { return ReaderRenderSpec{}; };
    const CallRef<ReaderRenderSpec> specRef(spec);
    build.run({.epub = epub, .spine = spine, .page = page, .pageCount = PAGES, .vertical = GetParam(), .spec = specRef},
              yield, glyphWarm);
    return fake.built;
  }

  GfxRenderer renderer;
  MappedInputManager input;
  RenderYield yield{input};
  ReaderGlyphWarm glyphWarm{renderer};
  NextChapterBuild build{renderer};
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
};

TEST_P(NextChapterBuildTest, BuildsOnTheLastFivePages) {
  EXPECT_TRUE(run(PAGES - 6).empty());
  EXPECT_EQ(fake.allReleased, 0);
  EXPECT_EQ(run(PAGES - 5), (Chapters{SPINE + 1}));
  EXPECT_EQ(fake.allReleased, 1);
  EXPECT_TRUE(run().empty());  // it is built now
  EXPECT_EQ(fake.allReleased, 1);
}

TEST_P(NextChapterBuildTest, LooksPastOneChapterOfOnePage) {
  fake.pagesOnCard[SPINE + 1] = 1;
  EXPECT_EQ(run(), (Chapters{SPINE + 2}));
  fake.pagesOnCard = {{SPINE + 1, 1}, {SPINE + 2, 1}};
  EXPECT_TRUE(run().empty());
  fake.pagesOnCard = {{SPINE + 1, 2}};
  EXPECT_TRUE(run().empty());
}

TEST_P(NextChapterBuildTest, NothingFollowsTheLastChapter) { EXPECT_TRUE(run(PAGES - 1, 7).empty()); }

TEST_P(NextChapterBuildTest, ATightHeapWaitsBeforeTheNextTry) {
  fake.maxAlloc = GetParam() ? 96 * 1024 - 1 : 64 * 1024 - 1;
  EXPECT_TRUE(run().empty());
  EXPECT_EQ(fake.allReleased, 1);
  fake.maxAlloc++;
  fake.now += 1499;
  EXPECT_TRUE(run().empty());
  EXPECT_EQ(fake.allReleased, 1);  // no second release for nothing
  fake.now += 1;
  EXPECT_EQ(run(), (Chapters{SPINE + 1}));
}

TEST_P(NextChapterBuildTest, AnUnpackedHorizontalChapterNeedsLess) {
  fake.unpacked = true;
  fake.maxAlloc = 48 * 1024;
  EXPECT_EQ(run().empty(), GetParam());
}

TEST_P(NextChapterBuildTest, InputCancelsABuildWhichIsTriedAgainLater) {
  yield.inputArrived();  // before the build: does not count
  fake.onBuildStep = [this] { yield.inputArrived(); };
  EXPECT_EQ(run(), (Chapters{SPINE + 1}));
  EXPECT_FALSE(fake.pagesOnCard.count(SPINE + 1));
  fake.onBuildStep = nullptr;
  EXPECT_TRUE(run().empty());
  for (int i = 0; i < 3; i++) {  // a cancel is not a failure
    fake.now += 1500;
    fake.onBuildStep = i < 2 ? std::function<void()>([this] { yield.inputArrived(); }) : nullptr;
    EXPECT_EQ(run(), (Chapters{SPINE + 1}));
  }
  EXPECT_TRUE(fake.pagesOnCard.count(SPINE + 1));
}

TEST_P(NextChapterBuildTest, GivesUpAfterTwoFailures) {
  fake.buildsFail = true;
  EXPECT_FALSE(run().empty());
  fake.now += 1500;
  EXPECT_FALSE(run().empty());
  fake.now += 1500;
  EXPECT_TRUE(run().empty());
  build.forgetFailures();
  EXPECT_FALSE(run().empty());
}

INSTANTIATE_TEST_SUITE_P(Directions, NextChapterBuildTest, testing::Bool(),
                         [](const auto& info) { return info.param ? "Vertical" : "Horizontal"; });

using HorizontalBuildTest = NextChapterBuildTest;
TEST_P(HorizontalBuildTest, AChapterWithOnlyItsFirstPagesIsNotBuilt) {
  fake.pagesOnCard[SPINE + 1] = 30;
  fake.partial.insert(SPINE + 1);
  EXPECT_EQ(run(), (Chapters{SPINE + 1}));
  EXPECT_FALSE(fake.partial.count(SPINE + 1));
}
INSTANTIATE_TEST_SUITE_P(Directions, HorizontalBuildTest, testing::Values(false));

}  // namespace
