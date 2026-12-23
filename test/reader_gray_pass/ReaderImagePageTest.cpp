#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "MappedInputManager.h"
#include "ReaderImagePage.h"
#include "RenderYield.h"

uint8_t* allocateBytes(const size_t size) { return new uint8_t[size](); }

namespace {

constexpr uint32_t PAGE = 0x00010002;

// What a render sends to the panel. The two bands of a plane are "band0+200" and "band200+200".
class ReaderImagePageTest : public testing::Test {
 protected:
  void SetUp() override { fake = {}; }

  std::string show(ReaderImagePage::Spec spec, const bool grays = true) {
    renderer.calls.clear();
    spec.key = PAGE;
    spec.gray.stripRows = 200;
    const auto drawPage = [this] { renderer.add("page"); };
    const auto drawPlanes = [this] {
      if (inputDuringPlanes) yield.inputArrived();
    };
    const auto wantsGray = [&] { return grays; };
    images.present(spec, CallRef<void>(drawPage), CallRef<void>(drawPlanes), CallRef<bool>(wantsGray),
                   {pagesUntilFull, forced});
    return renderer.calls;
  }
  // The render the main loop asked for once the page rested.
  std::string refine() {
    ReaderImagePage::Spec spec;
    spec.refineOnly = images.takeRequest(PAGE);
    return show(spec);
  }

  GfxRenderer renderer;
  MappedInputManager input;
  RenderYield yield{input};
  ReaderGrayPass grayPass{renderer};
  ReaderImagePage images{renderer, yield, grayPass};
  int pagesUntilFull = 5;
  bool forced = false;
  bool inputDuringPlanes = false;
};

const std::string PLANES =
    "wait L band0+200 upL0+200 band200+200 upL200+200 M band0+200 upM0+200 band200+200 upM200+200";

TEST_F(ReaderImagePageTest, ThePageComesInBlackAndWhiteAndItsGraysWhenItRests) {
  EXPECT_EQ(show({}), "page fast");
  EXPECT_EQ(images.queued(), PAGE);
  EXPECT_TRUE(images.pending());
  EXPECT_EQ(pagesUntilFull, 1);
  EXPECT_FALSE(images.requestQueued(PAGE + 1));
  EXPECT_TRUE(images.requestQueued(PAGE));
  EXPECT_FALSE(images.requestQueued(PAGE));
  EXPECT_TRUE(images.pending());
  EXPECT_EQ(refine(), "page " + PLANES + " gray B resync");
  EXPECT_FALSE(images.pending());
  EXPECT_EQ(fake.cacheReleases, 1);
}

TEST_F(ReaderImagePageTest, TheBaseIsCleanWhenThePanelMayHoldAnotherPicture) {
  pagesUntilFull = 0;  // the first page after a wake
  EXPECT_EQ(show({}), "page half");
  pagesUntilFull = 5;
  forced = true;
  EXPECT_EQ(show({}), "page half");
  EXPECT_FALSE(forced);
  renderer.grayPlanes = true;
  EXPECT_EQ(show({.asyncBw = true}), "page ~half");
  renderer.grayPlanes = false;
  pagesUntilFull = 1;
  EXPECT_EQ(show({.asyncBw = true}), "page ~fast");
}

TEST_F(ReaderImagePageTest, APageWithoutGraysQueuesNothing) {
  EXPECT_EQ(show({}, /*grays=*/false), "page fast");
  EXPECT_FALSE(images.pending());
  EXPECT_EQ(pagesUntilFull, 5);
  renderer.grays = false;  // the panel has none
  show({});
  EXPECT_FALSE(images.pending());
  EXPECT_FALSE(ReaderImagePage::hasGrayTones("mono.bmp"));
  EXPECT_TRUE(ReaderImagePage::hasGrayTones("color.bmp"));
  EXPECT_TRUE(ReaderImagePage::hasGrayTones("mono.png"));
}

TEST_F(ReaderImagePageTest, APageDrawnElsewhereGetsItsGraysToo) {
  images.queueGrays(PAGE, /*grayTones=*/true);
  EXPECT_TRUE(images.requestQueued(PAGE));
  EXPECT_EQ(refine(), "page " + PLANES + " gray B resync");
  images.queueGrays(PAGE, /*grayTones=*/false);
  EXPECT_FALSE(images.pending());
  fake.decodeFailed = true;  // the page must be drawn again
  images.queueGrays(PAGE, /*grayTones=*/false);
  EXPECT_TRUE(images.requestQueued(PAGE));
  EXPECT_FALSE(images.takeRequest(PAGE));
}

TEST_F(ReaderImagePageTest, APressEndsTheRefineAndForgetsIt) {
  show({});
  EXPECT_TRUE(images.cancel());
  EXPECT_FALSE(images.pending());
  EXPECT_FALSE(images.requestQueued(PAGE));
  show({});
  images.requestQueued(PAGE);
  EXPECT_FALSE(images.cancel());  // asked for already: the render frees the picture's cache
  EXPECT_FALSE(images.takeRequest(PAGE));
  show({});
  images.requestQueued(PAGE);
  inputDuringPlanes = true;
  EXPECT_EQ(refine().find("gray"), std::string::npos);
}

TEST_F(ReaderImagePageTest, OnlyInputDuringTheRefineEndsIt) {
  yield.inputArrived();  // the turn to this page
  show({});
  images.requestQueued(PAGE);
  EXPECT_NE(refine().find("gray"), std::string::npos);
}

TEST_F(ReaderImagePageTest, ARequestForAnotherPageIsForgotten) {
  show({});
  images.requestQueued(PAGE);
  EXPECT_FALSE(images.takeRequest(PAGE + 1));
  EXPECT_FALSE(images.takeRequest(PAGE));
}

TEST_F(ReaderImagePageTest, AbsoluteGraysFollowTheirBaseAtOnce) {
  ReaderImagePage::Spec spec;
  spec.absolute = true;
  EXPECT_EQ(show(spec), "page base-fast " + PLANES + " gray B resync");
  EXPECT_FALSE(images.pending());
  EXPECT_EQ(pagesUntilFull, 1);
  renderer.absoluteStarts = false;
  EXPECT_EQ(show(spec), "page base-fast show");
}

TEST_F(ReaderImagePageTest, APictureThatCouldNotBeDecodedIsDrawnAgainOnce) {
  fake.decodeFailed = true;
  EXPECT_EQ(show({}, /*grays=*/false), "page fast");
  EXPECT_TRUE(images.requestQueued(PAGE));
  EXPECT_FALSE(images.takeRequest(PAGE));  // the whole page, not the refine
  EXPECT_EQ(show({}), "page fast");
  EXPECT_TRUE(images.requestQueued(PAGE));
  EXPECT_TRUE(images.takeRequest(PAGE));  // it failed again: the refine, no second redraw
  EXPECT_EQ(show({}), "page fast");       // opened again later: one more try
  EXPECT_TRUE(images.requestQueued(PAGE));
  EXPECT_FALSE(images.takeRequest(PAGE));
}

}  // namespace
