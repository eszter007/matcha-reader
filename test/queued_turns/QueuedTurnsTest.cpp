#include <gtest/gtest.h>

#include "QueuedTurns.h"

TEST(QueuedTurns, CountsPressesInEitherDirection) {
  EXPECT_EQ(queueTurn(0, true), 1);
  EXPECT_EQ(queueTurn(2, true), 3);
  EXPECT_EQ(queueTurn(0, false), -1);
  EXPECT_EQ(queueTurn(-2, false), -3);
}

TEST(QueuedTurns, OppositePressesCancel) {
  EXPECT_EQ(queueTurn(1, false), 0);
  EXPECT_EQ(queueTurn(-1, true), 0);
}

TEST(QueuedTurns, StopsAtFourEitherWay) {
  EXPECT_EQ(queueTurn(kMaxQueuedTurns, true), kMaxQueuedTurns);
  EXPECT_EQ(queueTurn(-kMaxQueuedTurns, false), -kMaxQueuedTurns);
}

TEST(QueuedTurns, AFinishedChapterTakesThemAll) {
  const auto turns = splitQueuedForwardTurns(4, false, 8, 10);
  EXPECT_EQ(turns.now, 4);
  EXPECT_EQ(turns.held, 0);
}

TEST(QueuedTurns, ABuildingChapterTakesThemAllWhileThePagesExist) {
  const auto turns = splitQueuedForwardTurns(3, true, 2, 10);
  EXPECT_EQ(turns.now, 3);
  EXPECT_EQ(turns.held, 0);
}

// Page index 8 of 10 laid out so far, four presses queued: one lands on page 9, one steps onto the
// page still to be built, and two wait for that render.
TEST(QueuedTurns, ABuildingChapterHoldsTurnsPastItsFirstUnbuiltPage) {
  const auto turns = splitQueuedForwardTurns(4, true, 8, 10);
  EXPECT_EQ(turns.now, 2);
  EXPECT_EQ(turns.held, 2);
}

TEST(QueuedTurns, AlreadyPastTheBuiltPagesStillTakesOnlyOne) {
  const auto turns = splitQueuedForwardTurns(3, true, 10, 10);
  EXPECT_EQ(turns.now, 1);
  EXPECT_EQ(turns.held, 2);
}
