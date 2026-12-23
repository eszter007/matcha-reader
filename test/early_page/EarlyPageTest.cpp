#include <gtest/gtest.h>

#include "EarlyPage.h"

using Match = EarlyPage::PreviewMatch;

namespace {
// A size change: the page with the reader's text is drawn alone, numbered 10 by estimate.
void showPreview(EarlyPage& page) {
  page.beginLoad();
  page.countFrom(10);
  page.beginPreview();
  page.notePage(/*textOffset=*/500, /*glyphs=*/80);
  page.endPreview(/*pageDrawn=*/true);
}
}  // namespace

TEST(EarlyPage, TheSamePageIsNotDrawnTwice) {
  EarlyPage page;
  showPreview(page);
  EXPECT_TRUE(page.previewShown());
  EXPECT_EQ(page.reachedRealPage(13), 3);
  EXPECT_EQ(page.takePreview(13, 500, 80), Match::Same);
  EXPECT_FALSE(page.previewShown());
  EXPECT_EQ(page.takePreview(13, 500, 80), Match::NotThePreview);  // only once
}

TEST(EarlyPage, APageWithOtherTextIsDrawn) {
  EarlyPage page;
  showPreview(page);
  page.reachedRealPage(13);
  EXPECT_EQ(page.takePreview(13, 500, 79), Match::Differs);
  showPreview(page);
  page.reachedRealPage(13);
  EXPECT_EQ(page.takePreview(13, 501, 80), Match::Differs);
}

TEST(EarlyPage, AnotherPageEndsThePreview) {
  EarlyPage page;
  showPreview(page);
  page.reachedRealPage(13);
  EXPECT_EQ(page.takePreview(14, 500, 80), Match::NotThePreview);  // a turn made during the layout
  EXPECT_FALSE(page.previewShown());
}

TEST(EarlyPage, APreviewThatWasNotDrawnIsNotShown) {
  EarlyPage page;
  page.beginLoad();
  page.beginPreview();
  page.endPreview(/*pageDrawn=*/false);
  EXPECT_FALSE(page.previewShown());
}

TEST(EarlyPage, PagesOfTheFullLayoutAreNotTakenForThePreview) {
  EarlyPage page;
  showPreview(page);
  page.notePage(900, 10);  // drawn by the full layout
  page.reachedRealPage(13);
  EXPECT_EQ(page.takePreview(13, 500, 80), Match::Same);
}

TEST(EarlyPage, ALoadWithoutAnEstimateMovesNoPages) {
  EarlyPage page;
  showPreview(page);
  page.beginLoad();
  EXPECT_FALSE(page.previewShown());
  EXPECT_EQ(page.reachedRealPage(4), std::nullopt);
}

TEST(EarlyPage, ARepaintIsOwedOnce) {
  EarlyPage page;
  EXPECT_FALSE(page.takeRepaint());
  page.oweRepaint();
  EXPECT_TRUE(page.takeRepaint());
  EXPECT_FALSE(page.takeRepaint());
}

TEST(EarlyPage, ALentFramebufferOwesARepaint) {
  EarlyPage page;
  page.drawn(/*loanCount=*/4);
  page.oweRepaintIfLent(4);
  EXPECT_FALSE(page.takeRepaint());
  page.oweRepaintIfLent(5);
  EXPECT_TRUE(page.takeRepaint());
}

TEST(EarlyPage, DrawingThePageSettlesTheRepaint) {
  EarlyPage page;
  page.oweRepaint();
  page.drawn(1);
  EXPECT_FALSE(page.takeRepaint());
}

TEST(EarlyPage, MarksAreTakenOnce) {
  EarlyPage page;
  page.oweMarks();
  EXPECT_TRUE(page.marksOwed());
  EXPECT_TRUE(page.takeMarks());
  EXPECT_FALSE(page.marksOwed());
  EXPECT_FALSE(page.takeMarks());
}
