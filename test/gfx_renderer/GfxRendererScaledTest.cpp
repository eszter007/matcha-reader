// The real GfxRenderer at a UI scale of 1.5: callers keep their units, the panel gets 1.5 times the pixels.

#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>

#include "BoxFont.h"

namespace {
constexpr int FONT = 1;

struct Box {
  int left = 9999, top = 9999, right = -1, bottom = -1;  // inclusive
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

class GfxRendererScaledTest : public testing::Test {
 protected:
  void SetUp() override {
    latin.add(' ', 0, 0, 12);
    latin.add('A', 30, 36, 30);
    renderer.begin();
    renderer.insertFont(FONT, latin.family());
    renderer.clearScreen();
  }

  // In panel pixels.
  Box ink() const {
    const GfxRenderer::PhysicalScope physical(renderer);
    Box box;
    for (int y = 0; y < renderer.getScreenHeight(); y++) {
      for (int x = 0; x < renderer.getScreenWidth(); x++) {
        if (!renderer.readPixel(x, y)) continue;
        box = {std::min(box.left, x), std::min(box.top, y), std::max(box.right, x), std::max(box.bottom, y)};
      }
    }
    return box;
  }

  BoxFont latin{36};
  HalDisplay display;
  GfxRenderer renderer{display};
};

TEST_F(GfxRendererScaledTest, ScreenIsMeasuredInCallerUnits) {
  EXPECT_EQ(renderer.getScreenWidth(), 320);
  const GfxRenderer::PhysicalScope physical(renderer);
  EXPECT_EQ(renderer.getScreenWidth(), 480);
  EXPECT_EQ(renderer.getScreenHeight(), 800);
}

TEST_F(GfxRendererScaledTest, FilledRectCoversTheScaledPixels) {
  renderer.fillRect(20, 40, 100, 60);
  const Box box = ink();
  EXPECT_EQ(box.left, 30);
  EXPECT_EQ(box.top, 60);
  EXPECT_EQ(box.width(), 150);
  EXPECT_EQ(box.height(), 90);
}

TEST_F(GfxRendererScaledTest, TextIsMeasuredAsDrawn) {
  renderer.drawText(FONT, 20, 40, "AA");
  const Box box = ink();
  EXPECT_EQ(box.left, 30);
  EXPECT_EQ(box.width(), 60);  // the font is cut for the panel, not enlarged
  EXPECT_EQ(renderer.getTextWidth(FONT, "AA"), 40);
}

TEST_F(GfxRendererScaledTest, TextAtAScaleIsMeasuredAsDrawn) {
  renderer.drawTextScaled(FONT, 20, 40, "AA", 512);
  const Box box = ink();
  EXPECT_EQ(box.left, 30);
  EXPECT_EQ(box.width(), 120);
  EXPECT_EQ(renderer.getTextWidthScaled(FONT, "AA", 512), 80);
}

TEST_F(GfxRendererScaledTest, LetterSpacingGrowsWithTheScale) {
  renderer.drawText(FONT, 20, 40, "AA", true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, 4);
  const Box box = ink();
  EXPECT_NEAR(box.width(), 66, 6);  // 6 panel pixels between the letters, and maybe after the last
  EXPECT_GT(box.width(), 60);
}

TEST_F(GfxRendererScaledTest, PhysicalScopeDrawsPanelPixelsAndEnds) {
  {
    const GfxRenderer::PhysicalScope outer(renderer);
    {
      const GfxRenderer::PhysicalScope inner(renderer);
    }
    renderer.fillRect(20, 40, 100, 60);  // still in panel pixels after the inner one ended
  }
  EXPECT_EQ(ink().width(), 100);
  EXPECT_EQ(renderer.getScreenWidth(), 320);
}
}  // namespace
