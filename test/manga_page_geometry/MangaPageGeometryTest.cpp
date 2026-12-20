#include <gtest/gtest.h>

#include "MangaPageGeometry.h"

namespace {
constexpr int SCREEN_W = 480;
constexpr int SCREEN_H = 800;

void expectCachedSizeGivesSameGeometry(const int imgWidth, const int imgHeight, const int screenW, const int screenH) {
  const FullPageGeom fromImage = computeFullPageGeom(imgWidth, imgHeight, screenW, screenH);
  FullPageGeom fromCache;
  ASSERT_TRUE(fullPageGeomFromCachedSize(fromImage.destWidth, fromImage.destHeight, screenW, screenH, fromCache))
      << imgWidth << "x" << imgHeight;
  EXPECT_EQ(fromCache.x, fromImage.x);
  EXPECT_EQ(fromCache.y, fromImage.y);
  EXPECT_EQ(fromCache.destWidth, fromImage.destWidth);
  EXPECT_EQ(fromCache.destHeight, fromImage.destHeight);
  EXPECT_EQ(fromCache.screenW, fromImage.screenW);
  EXPECT_EQ(fromCache.screenH, fromImage.screenH);
  EXPECT_EQ(fromCache.rotated, fromImage.rotated);
}
}  // namespace

// 480 / (1125 / 1600) = 682.67: 683 rows, and the 117 left over split 58 above and 59 below.
TEST(MangaPageGeometry, FitsAPortraitPageToTheScreenWidth) {
  const FullPageGeom g = computeFullPageGeom(1125, 1600, SCREEN_W, SCREEN_H);
  EXPECT_FALSE(g.rotated);
  EXPECT_EQ(g.destWidth, 480);
  EXPECT_EQ(g.destHeight, 683);
  EXPECT_EQ(g.x, 0);
  EXPECT_EQ(g.y, 58);
}

TEST(MangaPageGeometry, TurnsALandscapePageOnAPortraitScreen) {
  const FullPageGeom g = computeFullPageGeom(1600, 800, SCREEN_W, SCREEN_H);
  EXPECT_TRUE(g.rotated);
  EXPECT_EQ(g.screenW, 800);
  EXPECT_EQ(g.screenH, 480);
  EXPECT_EQ(g.destWidth, 800);
  EXPECT_EQ(g.destHeight, 400);
  EXPECT_EQ(g.y, 40);
}

TEST(MangaPageGeometry, TurnsAPortraitPageOnALandscapeScreen) {
  const FullPageGeom g = computeFullPageGeom(900, 1600, SCREEN_H, SCREEN_W);
  EXPECT_TRUE(g.rotated);
  EXPECT_EQ(g.screenW, 480);
  EXPECT_EQ(g.screenH, 800);
}

TEST(MangaPageGeometry, KeepsAPageSmallerThanTheScreenAtItsSize) {
  const FullPageGeom g = computeFullPageGeom(200, 300, SCREEN_W, SCREEN_H);
  EXPECT_EQ(g.destWidth, 200);
  EXPECT_EQ(g.destHeight, 300);
  EXPECT_EQ(g.x, 140);
  EXPECT_EQ(g.y, 250);
}

TEST(MangaPageGeometry, ACachedPageGivesTheGeometryOfItsImage) {
  expectCachedSizeGivesSameGeometry(1125, 1600, SCREEN_W, SCREEN_H);
  expectCachedSizeGivesSameGeometry(700, 1600, SCREEN_W, SCREEN_H);
  expectCachedSizeGivesSameGeometry(1600, 1125, SCREEN_W, SCREEN_H);
  expectCachedSizeGivesSameGeometry(1125, 1600, SCREEN_H, SCREEN_W);
}

TEST(MangaPageGeometry, RefusesACachedSizeThatIsNotThisScreensFit) {
  FullPageGeom g;
  EXPECT_FALSE(fullPageGeomFromCachedSize(528, 792, SCREEN_W, SCREEN_H, g));  // fitted to a larger screen
  EXPECT_FALSE(fullPageGeomFromCachedSize(300, 450, SCREEN_W, SCREEN_H, g));  // touches no edge
  EXPECT_FALSE(fullPageGeomFromCachedSize(480, 480, SCREEN_W, SCREEN_H, g));  // square: the rotation is unknown
}

TEST(MangaPageGeometry, EnlargesAPanelToFillTheScreen) {
  const PanelGeom g = computePanelGeom(240, 200, SCREEN_W, SCREEN_H, /*rotatePanels=*/false);
  EXPECT_FALSE(g.rotated);
  EXPECT_EQ(g.fitW, 480);
  EXPECT_EQ(g.fitH, 400);
  EXPECT_EQ(g.x, 0);
  EXPECT_EQ(g.y, 200);
}

TEST(MangaPageGeometry, TurnsAWidePanelOnlyWithRotatePanels) {
  const PanelGeom g = computePanelGeom(240, 120, SCREEN_W, SCREEN_H, /*rotatePanels=*/true);
  EXPECT_TRUE(g.rotated);
  EXPECT_EQ(g.fitW, 800);
  EXPECT_EQ(g.fitH, 400);
  EXPECT_EQ(g.x, 0);
  EXPECT_EQ(g.y, 40);
  EXPECT_FALSE(computePanelGeom(120, 240, SCREEN_W, SCREEN_H, /*rotatePanels=*/true).rotated);
}
