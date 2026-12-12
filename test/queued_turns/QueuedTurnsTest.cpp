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
