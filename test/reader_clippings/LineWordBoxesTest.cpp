#include <Epub/Page.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "clippings/LineWordBoxes.h"
#include "components/themes/BaseTheme.h"

namespace {

constexpr int FONT = 1;
constexpr int TOP = 20;
constexpr int LEFT = 10;

// One line at (5, 100): "one" at x 0, "two" at 30. fonts: a TextBlock font slot per word.
std::unique_ptr<PageLine> line(const int8_t letterSpacing, const std::vector<int32_t>& fonts = {},
                               const std::vector<uint8_t>& focusBoundary = {},
                               const std::vector<uint16_t>& focusSplitX = {}) {
  BlockStyle style;
  style.letterSpacing = letterSpacing;
  const std::vector<EpdFontFamily::Style> styles(2, EpdFontFamily::REGULAR);
  auto block = std::make_unique<TextBlock>(std::vector<std::string>{"one", "two"}, std::vector<int16_t>{0, 30}, styles,
                                           focusBoundary, focusSplitX, style, std::vector<std::string>{}, fonts);
  return std::make_unique<PageLine>(std::move(block), 5, 100);
}

LineWordBoxes boxesOf(const GfxRenderer& renderer, const PageLine& line) {
  return LineWordBoxes(renderer, line, FONT, LEFT, TOP, /*hideRuby=*/false);
}

// Word select draws the word again in white: it must land on the page's own.
TEST(LineWordBoxesTest, AWordDrawnAloneLandsOnThePage) {
  const auto spaced = line(/*letterSpacing=*/3, {-512, 0}, {0, 1}, {0, 10});
  GfxRenderer renderer;
  spaced->render(renderer, FONT, LEFT, TOP);
  const auto onPage = renderer.drawnWords;
  ASSERT_EQ(onPage.size(), 3u);  // "two" is drawn in two parts
  renderer.drawnWords.clear();
  const LineWordBoxes boxes = boxesOf(renderer, *spaced);
  boxes.draw(0, false);
  boxes.draw(1, false);
  ASSERT_EQ(renderer.drawnWords.size(), onPage.size());
  for (size_t i = 0; i < onPage.size(); i++) {
    EXPECT_EQ(renderer.drawnWords[i].x, onPage[i].x) << i;
    EXPECT_EQ(renderer.drawnWords[i].y, onPage[i].y) << i;
    EXPECT_EQ(renderer.drawnWords[i].tracking, 3) << i;
    EXPECT_FALSE(renderer.drawnWords[i].black) << i;
  }
}

TEST(LineWordBoxesTest, WidthCountsLetterSpacing) {
  GfxRenderer renderer;
  const auto plain = line(0);
  const auto spaced = line(2);
  EXPECT_EQ(boxesOf(renderer, *plain).width(1), 24);
  EXPECT_EQ(boxesOf(renderer, *spaced).width(1), 30);
}

TEST(LineWordBoxesTest, WidthCountsTheBoldPrefixOfFocusReading) {
  GfxRenderer renderer;
  const auto focused = line(0, {}, {0, 1}, {0, 11});
  EXPECT_EQ(boxesOf(renderer, *focused).width(1), 11 + 16);
}

TEST(LineWordBoxesTest, ABoxEndsAtTheNextWord) {
  GfxRenderer renderer;
  const auto two = line(0);
  const LineWordBoxes boxes = boxesOf(renderer, *two);
  EXPECT_EQ(boxes.box(0, 40).width, 30);
  EXPECT_EQ(boxes.box(1, 40).width, 40);
}

}  // namespace
