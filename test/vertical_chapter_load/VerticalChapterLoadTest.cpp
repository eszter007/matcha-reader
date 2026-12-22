#include <gtest/gtest.h>

#include "VerticalChapterLoad.h"

namespace {
constexpr int NONE = VerticalChapterLoad::NO_PAGE;

void expectNothingLeft(const VerticalChapterLoad& load) {
  EXPECT_FALSE(load.loading());
  EXPECT_FALSE(load.finished());
  EXPECT_FALSE(load.pageDrawn());
  EXPECT_EQ(load.page(), NONE);
}

int turn(VerticalChapterLoad& load) {
  int requested = NONE;
  load.turnForward([&](const int page) { requested = page; });
  return requested;
}
}  // namespace

TEST(VerticalChapterLoad, StartsIdle) {
  VerticalChapterLoad load;
  expectNothingLeft(load);
  EXPECT_FALSE(load.dropped());
}

TEST(VerticalChapterLoad, KeepsTheDrawnPageWhenTheChapterEndsOnIt) {
  VerticalChapterLoad load;
  load.begin(3);
  EXPECT_TRUE(load.loading());
  EXPECT_EQ(load.page(), 3);
  EXPECT_FALSE(load.pageDrawn());
  load.reachPage(3);
  load.markPageDrawn();
  EXPECT_EQ(load.finishBetweenFrames(NONE), 3);
  EXPECT_FALSE(load.loading());
  EXPECT_TRUE(load.takeFinished());
  EXPECT_FALSE(load.takeFinished());
  EXPECT_TRUE(load.takeDrawnPage(3));
  expectNothingLeft(load);
}

TEST(VerticalChapterLoad, DrawsAgainWhenTheChapterLandsElsewhere) {
  VerticalChapterLoad load;
  load.begin(3);
  load.reachPage(3);
  load.markPageDrawn();
  load.stop();
  EXPECT_FALSE(load.takeDrawnPage(5));
  expectNothingLeft(load);
}

TEST(VerticalChapterLoad, AnUndrawnPageIsNeverKept) {
  VerticalChapterLoad load;
  load.begin(3);
  load.stop();
  EXPECT_FALSE(load.takeDrawnPage(3));
}

TEST(VerticalChapterLoad, ATurnBeforeTheFirstPageCountsFromTheTarget) {
  VerticalChapterLoad load;
  load.begin(0);
  EXPECT_EQ(turn(load), 1);
  load.reachPage(0);  // the page before the one asked for does not serve the turn
  load.markPageDrawn();
  EXPECT_EQ(load.finishBetweenFrames(NONE), 1);
}

TEST(VerticalChapterLoad, AServedTurnIsNotReplayed) {
  VerticalChapterLoad load;
  load.begin(0);
  load.reachPage(0);
  EXPECT_EQ(turn(load), 1);
  load.reachPage(1);
  EXPECT_EQ(turn(load), 2);
  load.reachPage(2);
  EXPECT_EQ(load.finishBetweenFrames(NONE), 2);
}

TEST(VerticalChapterLoad, TheSectionsOwnRequestComesAfterTheReadersTurn) {
  VerticalChapterLoad load;
  load.begin(4);
  EXPECT_EQ(load.finishBetweenFrames(6), 6);
  load.begin(4);
  turn(load);
  EXPECT_EQ(load.finishBetweenFrames(9), 5);
}

TEST(VerticalChapterLoad, APercentJumpHasNoPageToTurnFrom) {
  VerticalChapterLoad load;
  load.begin(NONE);
  EXPECT_FALSE(load.turnForward([](int) { FAIL(); }));
  EXPECT_EQ(load.finishBetweenFrames(NONE), NONE);
}

// A chapter skip, a size change or the word lookup drops the chapter while it loads.
TEST(VerticalChapterLoad, DroppingWhileLoadingLeavesNothingBehind) {
  VerticalChapterLoad load;
  load.begin(7);
  load.reachPage(7);
  load.markPageDrawn();
  turn(load);
  load.drop();
  expectNothingLeft(load);
  EXPECT_TRUE(load.dropped());
  EXPECT_FALSE(load.takeFinished());

  load.renderStarted();
  EXPECT_FALSE(load.dropped());
  load.begin(0);  // the next chapter: the old turn and page do not reach it
  load.reachPage(0);
  EXPECT_EQ(load.finishBetweenFrames(NONE), 0);
}

// The chapter finished under an open toolbar, and a jump from there dropped it unplaced.
TEST(VerticalChapterLoad, DroppingAFinishedChapterForgetsTheFinish) {
  VerticalChapterLoad load;
  load.begin(2);
  load.finishBetweenFrames(NONE);
  EXPECT_TRUE(load.finished());
  load.drop();
  expectNothingLeft(load);
  EXPECT_TRUE(load.dropped());
  EXPECT_FALSE(load.takeFinished());
}

TEST(VerticalChapterLoad, DroppingAPlacedChapterBlocksNoTurn) {
  VerticalChapterLoad load;
  load.drop();
  EXPECT_FALSE(load.dropped());
  load.begin(0);
  load.stop();
  load.drop();
  EXPECT_FALSE(load.dropped());
}

TEST(VerticalChapterLoad, StopDoesNotTouchAFinishedOrDroppedChapter) {
  VerticalChapterLoad load;
  load.begin(1);
  load.finishBetweenFrames(NONE);
  load.stop();
  EXPECT_TRUE(load.finished());
  load.drop();
  load.stop();
  EXPECT_TRUE(load.dropped());
}

TEST(VerticalChapterLoad, RenumberingMovesThePageAndTheWaitingTurn) {
  VerticalChapterLoad load;
  load.begin(10);
  load.reachPage(10);
  turn(load);
  int sectionRequest = 11;
  load.shiftPages(-3, [&](const auto& shift) { sectionRequest = shift(sectionRequest); });
  EXPECT_EQ(sectionRequest, 8);
  EXPECT_EQ(load.page(), 7);
  EXPECT_EQ(load.finishBetweenFrames(NONE), 8);
}

TEST(VerticalChapterLoad, RenumberingStopsAtTheFirstPageAndKeepsNoPage) {
  VerticalChapterLoad load;
  load.begin(2);
  load.shiftPages(-5, [](const auto& shift) { EXPECT_EQ(shift(NONE), NONE); });
  EXPECT_EQ(load.page(), 0);
  EXPECT_EQ(load.finishBetweenFrames(NONE), 0);
}

TEST(VerticalChapterLoad, ARenderDuringTheLoadChangesNothing) {
  VerticalChapterLoad load;
  load.begin(1);
  load.renderStarted();
  EXPECT_TRUE(load.loading());
  load.finishBetweenFrames(NONE);
  load.renderStarted();
  EXPECT_TRUE(load.finished());
}

// A layout change: one render drops the chapter and lays it out again.
TEST(VerticalChapterLoad, LoadsAgainRightAfterADrop) {
  VerticalChapterLoad load;
  load.begin(4);
  turn(load);
  load.drop();
  EXPECT_FALSE(load.turnForward([](int) { FAIL(); }));
  load.begin(2);
  EXPECT_TRUE(load.loading());
  EXPECT_FALSE(load.dropped());
  load.stop();
  EXPECT_EQ(load.page(), 2);
}

TEST(VerticalChapterLoad, TellsAPageShownInPlaceOfTheOneAskedFor) {
  VerticalChapterLoad load;
  load.begin(5);
  load.reachPage(8);
  load.markPageDrawn();
  EXPECT_TRUE(load.strayedTo(load.finishBetweenFrames(NONE)));
}

TEST(VerticalChapterLoad, ATurnAfterAStrayPageCounts) {
  VerticalChapterLoad load;
  load.begin(5);
  load.reachPage(8);
  load.markPageDrawn();
  turn(load);
  EXPECT_FALSE(load.strayedTo(load.finishBetweenFrames(NONE)));
}

TEST(VerticalChapterLoad, AnAskedForPageIsNotStray) {
  VerticalChapterLoad load;
  load.begin(10);
  load.shiftPages(-3, [](const auto&) {});
  load.reachPage(7);
  load.markPageDrawn();
  EXPECT_FALSE(load.strayedTo(7));
  load.begin(10);
  turn(load);  // before any page was drawn
  load.reachPage(11);
  load.markPageDrawn();
  EXPECT_FALSE(load.strayedTo(11));
}

TEST(VerticalChapterLoad, ATurnDecidesWhenTheLayoutEndsInsideRender) {
  VerticalChapterLoad load;
  load.begin(3);
  load.reachPage(3);
  load.markPageDrawn();
  turn(load);
  EXPECT_EQ(load.finishInsideRender(NONE), 4);
  EXPECT_FALSE(load.loading());
  EXPECT_FALSE(load.finished());
}

TEST(VerticalChapterLoad, TheSavedPlaceDecidesWithoutATurnOrADrawnPage) {
  VerticalChapterLoad load;
  load.begin(3);
  load.reachPage(3);
  load.markPageDrawn();
  EXPECT_EQ(load.finishInsideRender(NONE), NONE);
  load.begin(3);
  turn(load);  // counted from an estimate that no drawn page confirmed
  EXPECT_EQ(load.finishInsideRender(4), NONE);
}

TEST(VerticalChapterLoad, WhileLoadingRunsOnlyDuringTheLayout) {
  VerticalChapterLoad load;
  int runs = 0;
  const auto use = [&runs] { ++runs; };
  EXPECT_FALSE(load.whileLoading(use));
  load.begin(3);
  EXPECT_TRUE(load.whileLoading(use));
  load.stop();
  EXPECT_FALSE(load.whileLoading(use));
  load.begin(3);
  load.drop();
  EXPECT_FALSE(load.whileLoading(use));
  EXPECT_EQ(runs, 1);
}
