#include <Arduino.h>
#include <gtest/gtest.h>

#include <limits>

#include "AutoPageTurn.h"

namespace {

class AutoPageTurnTest : public testing::Test {
 protected:
  void SetUp() override { fakeMillis = 100000; }
  AutoPageTurn timer;
};

TEST_F(AutoPageTurnTest, OffAndUnknownOptionsStop) {
  EXPECT_TRUE(timer.select(2));
  EXPECT_FALSE(timer.select(0));
  EXPECT_FALSE(timer.isActive());
  EXPECT_TRUE(timer.select(4));
  EXPECT_FALSE(timer.select(AutoPageTurn::OPTION_COUNT));
  EXPECT_FALSE(timer.isActive());
  EXPECT_FALSE(timer.due());
}

TEST_F(AutoPageTurnTest, NoRateBeforeTheFirstSelect) { EXPECT_EQ(timer.pagesPerMinute(), 0UL); }

TEST_F(AutoPageTurnTest, TurnsOnceEachInterval) {
  timer.select(3);  // 6 pages a minute
  EXPECT_EQ(timer.pagesPerMinute(), 6UL);
  fakeMillis += 9999;
  EXPECT_FALSE(timer.due());
  fakeMillis += 1;
  EXPECT_TRUE(timer.due());
  timer.noteTurn();
  EXPECT_FALSE(timer.due());
  fakeMillis += 10000;
  EXPECT_TRUE(timer.due());
}

TEST_F(AutoPageTurnTest, AManualTurnRestartsTheInterval) {
  timer.select(4);  // every 5 s
  fakeMillis += 4000;
  timer.noteTurn();
  fakeMillis += 4000;
  EXPECT_FALSE(timer.due());
  EXPECT_EQ(timer.msSinceTurn(), 4000UL);
  fakeMillis += 1000;
  EXPECT_TRUE(timer.due());
}

TEST_F(AutoPageTurnTest, StoppedTimerIsNeverDue) {
  timer.select(1);
  fakeMillis += 60000;
  timer.stop();
  EXPECT_FALSE(timer.due());
  // The time of the last turn still counts for the manual-turn gap.
  EXPECT_EQ(timer.msSinceTurn(), 60000UL);
}

TEST_F(AutoPageTurnTest, KeepsTheDeviceAwakeOnlyWhileReading) {
  EXPECT_FALSE(timer.keepsDeviceAwake(true));
  timer.select(1);
  EXPECT_TRUE(timer.keepsDeviceAwake(true));
  EXPECT_FALSE(timer.keepsDeviceAwake(false));
  timer.stop();
  EXPECT_FALSE(timer.keepsDeviceAwake(true));
}

TEST_F(AutoPageTurnTest, SurvivesTheMillisWrap) {
  fakeMillis = std::numeric_limits<unsigned long>::max() - 1000;
  timer.select(4);
  fakeMillis = 3999;  // 5000 ms later, past the wrap
  EXPECT_TRUE(timer.due());
}

}  // namespace
