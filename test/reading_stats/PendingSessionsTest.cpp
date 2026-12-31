// Sessions waiting for the clock survive a rewrite of their file that fails or is cut off.
#include <HalStorage.h>
#include <SdSystemDir.h>
#include <TrustedTime.h>
#include <gtest/gtest.h>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

#include "ReadingStatsStore.h"
#include "stats/PendingSessions.h"
#include "sync/ReadingSessionLog.h"
#include "test/ScopedTempDir.h"
#include "util/StatsDay.h"

namespace {
int64_t period = 0;
int64_t correctedPeriod = 0;  // 0: none
}  // namespace

namespace trustedtime {
int64_t estimatePeriod() { return period; }
bool clockCorrection(int64_t& deltaSecs, int64_t& of) {
  deltaSecs = 0;
  of = correctedPeriod;
  return correctedPeriod != 0;
}
void clearClockCorrection() { correctedPeriod = 0; }
}  // namespace trustedtime

namespace {
int64_t loggedCorrection = 0;
bool logWritable = true;
}  // namespace
bool readingSessionLog::recordClockCorrection(const int64_t of, int64_t) {
  if (logWritable) loggedCorrection = of;
  return logWritable;
}

namespace statsday {
void localDate(const time_t t, tm& out) { localtime_r(&t, &out); }
}  // namespace statsday

namespace {
class PendingSessionsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    testRoot() = tempDir_.path().string();
    HalFileTest::reset();
    ASSERT_TRUE(std::filesystem::create_directories(testRoot() + "/system"));
    READING_STATS_STORE = ReadingStatsStore{};
    path = testRoot() + sdsystem::path("stats_pending.bin");
    temp = testRoot() + sdsystem::path("stats_pending.tmp");
    now = static_cast<int64_t>(time(nullptr));
  }

  // One session of an earlier period, which flush() writes to the stats, and one that has to wait.
  void addOneOfEach() {
    period = 1;
    ASSERT_TRUE(pendingsessions::add(now, 10, nullptr, "ja"));
    period = 2;
    ASSERT_TRUE(pendingsessions::add(now, 7, nullptr, "ja"));
  }

  static uint32_t recordedMinutes() {
    READING_STATS_STORE = ReadingStatsStore{};
    return READING_STATS_STORE.loadFromFile() ? READING_STATS_STORE.getTotalMinutes() : UINT32_MAX;
  }

  // The clock was lost again: nothing has to wait any more.
  static uint32_t minutesOnceNothingWaits() {
    period = 3;
    pendingsessions::flush();
    return recordedMinutes();
  }

  ScopedTempDir tempDir_;
  std::string path;
  std::string temp;
  int64_t now = 0;
};
}  // namespace

TEST_F(PendingSessionsTest, WritesWhatNeedNotWait) {
  addOneOfEach();
  pendingsessions::flush();
  EXPECT_EQ(recordedMinutes(), 10u);
  EXPECT_EQ(minutesOnceNothingWaits(), 17u);
  EXPECT_FALSE(std::filesystem::exists(path));
  EXPECT_FALSE(std::filesystem::exists(temp));
}

// The session log needs the correction after it is forgotten here.
TEST_F(PendingSessionsTest, CorrectionGoesToTheSessionLogFirst) {
  period = 0;
  correctedPeriod = 5;
  logWritable = false;
  pendingsessions::flush();
  EXPECT_EQ(correctedPeriod, 5);

  logWritable = true;
  pendingsessions::flush();
  EXPECT_EQ(loggedCorrection, 5);
  EXPECT_EQ(correctedPeriod, 0);
}

TEST_F(PendingSessionsTest, FailedReplaceKeepsTheWaitingSession) {
  addOneOfEach();
  correctedPeriod = 1;
  HalFileTest::failNextReplace = true;
  pendingsessions::flush();
  EXPECT_EQ(correctedPeriod, 1) << "still needed for the sessions in the kept file";
  correctedPeriod = 0;
  EXPECT_EQ(minutesOnceNothingWaits(), 27u) << "the first one counts again, the waiting one is not lost";
}

// Power lost after the old file was moved away: the finished temp file holds the waiting session.
TEST_F(PendingSessionsTest, FlushFindsTheSessionsOfACutOffRewrite) {
  addOneOfEach();
  std::filesystem::copy_file(path, testRoot() + "/before");
  pendingsessions::flush();
  std::filesystem::rename(path, temp);
  std::filesystem::rename(testRoot() + "/before", path + ".bak");
  EXPECT_EQ(minutesOnceNothingWaits(), 17u);
  EXPECT_EQ(minutesOnceNothingWaits(), 17u) << "the old file must not come back";
}

// The same, with the old file not removed yet.
TEST_F(PendingSessionsTest, OldFileOfAFinishedRewriteDoesNotComeBack) {
  addOneOfEach();
  std::filesystem::copy_file(path, testRoot() + "/before");
  pendingsessions::flush();
  std::filesystem::rename(testRoot() + "/before", path + ".bak");
  pendingsessions::flush();
  EXPECT_EQ(minutesOnceNothingWaits(), 17u);
  EXPECT_EQ(minutesOnceNothingWaits(), 17u);
}

TEST_F(PendingSessionsTest, AddKeepsTheSessionsOfACutOffRewrite) {
  addOneOfEach();
  pendingsessions::flush();
  std::filesystem::rename(path, temp);
  ASSERT_TRUE(pendingsessions::add(now, 3, nullptr, "ja"));
  EXPECT_EQ(minutesOnceNothingWaits(), 20u);
}

// The caller adds the minutes again after a false.
TEST_F(PendingSessionsTest, AFailedCloseCountsTheSessionOnce) {
  period = 1;
  HalFileTest::failNextClose = true;
  if (!pendingsessions::add(now, 3, nullptr, "ja")) {
    ASSERT_TRUE(pendingsessions::add(now, 3, nullptr, "ja"));
  }
  EXPECT_EQ(minutesOnceNothingWaits(), 3u);
}

TEST_F(PendingSessionsTest, AddReportsAFailedCloseThatLostTheSession) {
  period = 1;
  HalFileTest::failNextClose = HalFileTest::emptyOnFailedClose = true;
  EXPECT_FALSE(pendingsessions::add(now, 3, nullptr, "ja"));
}

TEST_F(PendingSessionsTest, AShortAppendDoesNotHideLaterSessions) {
  period = 1;
  ASSERT_TRUE(pendingsessions::add(now, 10, nullptr, "ja"));
  HalFileTest::nextWriteTakes = 9;
  EXPECT_FALSE(pendingsessions::add(now, 3, nullptr, "ja"));
  ASSERT_TRUE(pendingsessions::add(now, 3, nullptr, "ja"));
  EXPECT_EQ(minutesOnceNothingWaits(), 13u);
}
