#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <optional>
#include <tuple>
#include <utility>

#include "PageTapText.h"
#include "TestPages.h"

namespace {

constexpr int FONT = 1;
constexpr int TOP = 20;
constexpr int LEFT = 10;

// horizontalPage() has its line at x 15 to 99, y 120 to 136, with the margins applied. Half a line is 8 px.
class PageTapTextTest : public testing::Test {
 protected:
  void record(const Page& page) { taps.record(renderer, page, FONT, TOP, LEFT, hideRuby); }
  bool pageHit(const Page& page, const int x, const int y, const int reach) const {
    return textAt(renderer, page, FONT, TOP, LEFT, hideRuby, x, y, reach);
  }

  bool hideRuby = false;
  GfxRenderer renderer;
  PageTapText taps;
};

TEST_F(PageTapTextTest, NoAnswerBeforeAPageIsRecorded) { EXPECT_EQ(taps.hit(20, 125, 1), std::nullopt); }

TEST_F(PageTapTextTest, ReachIsCountedInHalfLines) {
  const Page page = horizontalPage();
  record(page);
  for (const auto& [y, reach, expected] :
       {std::tuple{112, 1, true}, std::tuple{111, 1, false}, std::tuple{111, 2, true}, std::tuple{104, 2, true},
        std::tuple{103, 2, false}, std::tuple{143, 1, true}, std::tuple{144, 1, false}, std::tuple{144, 2, true}}) {
    EXPECT_EQ(taps.hit(20, y, reach), expected) << y << " " << reach;
    EXPECT_EQ(pageHit(page, 20, y, reach), expected) << y << " " << reach;
  }
  EXPECT_EQ(taps.hit(7, 125, 1), true);
  EXPECT_EQ(taps.hit(6, 125, 1), false);
  EXPECT_EQ(taps.hit(106, 125, 1), true);
  EXPECT_EQ(taps.hit(107, 125, 1), false);
}

TEST_F(PageTapTextTest, AnEmptyPageHasNoText) {
  const Page page;
  record(page);
  EXPECT_EQ(taps.hit(20, 125, 1), false);
  EXPECT_FALSE(pageHit(page, 20, 125, 1));
}

TEST_F(PageTapTextTest, APageWithTooManyLinesGivesNoAnswer) {
  Page page;
  for (int i = 0; i < 64; i++) page.elements.push_back(std::move(horizontalPage().elements[0]));
  record(page);
  EXPECT_EQ(taps.hit(20, 125, 1), true);
  page.elements.push_back(std::move(horizontalPage().elements[0]));
  record(page);
  EXPECT_EQ(taps.hit(20, 125, 1), std::nullopt);
  EXPECT_TRUE(pageHit(page, 20, 125, 1));
}

TEST_F(PageTapTextTest, APageBeingRecordedGivesNoAnswer) {
  static PageTapText* shared = nullptr;
  static int asked = 0;
  shared = &taps;
  asked = 0;
  record(horizontalPage());
  ASSERT_EQ(taps.hit(20, 125, 1), true);
  renderer.onMeasure = [] {
    ++asked;
    EXPECT_EQ(shared->hit(20, 125, 1), std::nullopt);
  };
  record(horizontalPage());
  EXPECT_GT(asked, 0);
  EXPECT_EQ(taps.hit(20, 125, 1), true);
}

TEST_F(PageTapTextTest, VerticalTextReachesHalfACellFurtherPerStep) {
  const VerticalPage page = verticalPage();  // cells 8 px wide at x 210, y 20 to 52
  const auto at = [&](const int x, const int y, const int reach) {
    return textAt(renderer, page, FONT, TOP, LEFT, x, y, reach);
  };
  EXPECT_TRUE(at(210, 20, 1));
  EXPECT_FALSE(at(209, 20, 1));
  EXPECT_FALSE(at(218, 30, 1));
  EXPECT_TRUE(at(206, 20, 2));
  EXPECT_FALSE(at(205, 20, 2));
  EXPECT_TRUE(at(214, 55, 2));
  EXPECT_FALSE(at(214, 56, 2));
}

// Shown ruby moves the line down by half an ascender (6 px); without it the line keeps its place.
TEST_F(PageTapTextTest, HiddenRubyDoesNotMoveTheLine) {
  const Page page = horizontalPage({}, {"a", "", ""});
  record(page);
  EXPECT_EQ(taps.hit(20, 117, 1), false);
  EXPECT_FALSE(pageHit(page, 20, 117, 1));
  EXPECT_EQ(taps.hit(20, 149, 1), true);
  hideRuby = true;
  record(page);
  EXPECT_EQ(taps.hit(20, 112, 1), true);
  EXPECT_TRUE(pageHit(page, 20, 112, 1));
  EXPECT_EQ(taps.hit(20, 144, 1), false);
}

}  // namespace
