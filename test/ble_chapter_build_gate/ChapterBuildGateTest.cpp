#include <gtest/gtest.h>

#include "activities/reader/ChapterBuildGate.h"
#include "activities/reader/SectionBuildPolicy.h"

namespace {
bleturner::Status radio() { return bleturner::Status{}; }
}  // namespace

TEST(ChapterBuildGate, RunsWithTheRadioOff) {
  EXPECT_TRUE(chapterBuildMayRun(radio()));
  auto idle = radio();
  idle.idleStopped = true;  // stopped for this build, or for idleness
  EXPECT_TRUE(chapterBuildMayRun(idle));
  auto refused = radio();
  refused.readerDeferred = true;  // refused for memory: it holds nothing
  EXPECT_TRUE(chapterBuildMayRun(refused));
}

// The radio did not stop within its budget (StillUp), or a start was still settling after it
// (NotHeld): it holds or is taking the heap the build needs.
TEST(ChapterBuildGate, RefusedWhileTheRadioHoldsOrTakesTheHeap) {
  auto up = radio();
  up.running = true;
  up.connected = true;
  EXPECT_FALSE(chapterBuildMayRun(up));
  auto stopping = radio();
  stopping.stopping = true;
  EXPECT_FALSE(chapterBuildMayRun(stopping));
  auto starting = radio();
  starting.starting = true;
  EXPECT_FALSE(chapterBuildMayRun(starting));
}

// The S31: the heap holds the build next to the running stack, so the radio stays up.
TEST(ChapterBuildGate, RunsBesideARadioWhoseHeapHoldsTheBuild) {
  auto up = radio();
  up.running = true;
  up.connected = true;
  up.buildFitsBeside = true;
  EXPECT_TRUE(chapterBuildMayRun(up));
}

namespace {
// A clock that only moves when the wait sleeps.
struct FakeClock {
  uint32_t nowMs = 1000;
  unsigned asks = 0;
  bool wait(const uint32_t readyAtMs, const uint32_t waitMs) {
    const uint32_t started = nowMs;
    return waitForBuildRoom(
        [&] {
          ++asks;
          return nowMs - started >= readyAtMs;
        },
        [&] { return nowMs; }, [&](const uint32_t ms) { nowMs += ms; }, waitMs, 50);
  }
};
}  // namespace

TEST(ChapterBuildGate, ReadyAtOnceDoesNotWait) {
  FakeClock clock;
  EXPECT_TRUE(clock.wait(0, 5000));
  EXPECT_EQ(clock.nowMs, 1000u);
  EXPECT_EQ(clock.asks, 1u);
}

// The radio stops a little after the module's own 3 s budget: the build waits for it.
TEST(ChapterBuildGate, RadioThatStopsAfterASecondLetsTheBuildRun) {
  FakeClock clock;
  EXPECT_TRUE(clock.wait(1000, 5000));
  EXPECT_GE(clock.nowMs - 1000, 1000u);
  EXPECT_LT(clock.nowMs - 1000, 1050u);
}

TEST(ChapterBuildGate, RadioThatNeverStopsIsRefusedAfterTheWait) {
  FakeClock clock;
  EXPECT_FALSE(clock.wait(UINT32_MAX, 5000));
  EXPECT_GE(clock.nowMs - 1000, 5000u);
  EXPECT_LT(clock.nowMs - 1000, 5050u);
}

// The first ask is the module's own stop, which can take seconds: the extra wait starts after it.
TEST(ChapterBuildGate, TheWaitStartsAfterASlowFirstAsk) {
  uint32_t nowMs = 0;
  unsigned asks = 0;
  const bool ok = waitForBuildRoom(
      [&] {
        if (asks++ == 0) nowMs += 3000;
        return false;
      },
      [&] { return nowMs; }, [&](const uint32_t ms) { nowMs += ms; }, 5000, 50);
  EXPECT_FALSE(ok);
  EXPECT_GE(nowMs, 8000u);
  EXPECT_LT(nowMs, 8050u);
}

namespace {
ParkedBuild parked() {
  return {.open = true, .gaveUp = true, .radioWaits = true, .turnWaiting = false, .restingMs = PARKED_BUILD_REST_MS};
}
}  // namespace

TEST(ParkedBuildPolicy, ClosesTheBuildTheRadioWaitsFor) { EXPECT_TRUE(ParkedBuildPolicy{}.shouldClose(parked())); }

TEST(ParkedBuildPolicy, KeepsEveryOtherBuild) {
  const ParkedBuildPolicy policy;
  auto none = parked();
  none.open = false;
  EXPECT_FALSE(policy.shouldClose(none));
  auto running = parked();
  running.gaveUp = false;  // the background build goes on and lets the radio go when it ends
  EXPECT_FALSE(policy.shouldClose(running));
  auto noRemote = parked();
  noRemote.radioWaits = false;
  EXPECT_FALSE(policy.shouldClose(noRemote));
}

TEST(ParkedBuildPolicy, WaitsWhileTheReaderTurnsPages) {
  const ParkedBuildPolicy policy;
  auto turning = parked();
  turning.turnWaiting = true;
  EXPECT_FALSE(policy.shouldClose(turning));
  auto justDrawn = parked();
  justDrawn.restingMs = PARKED_BUILD_REST_MS - 1;
  EXPECT_FALSE(policy.shouldClose(justDrawn));
}

// The chapter keeps failing: the rest is tried again twice, each time after a close and only once. After
// that the radio still comes back after every turn past the saved pages.
TEST(ParkedBuildPolicy, TriesTheRestAgainALimitedNumberOfTimes) {
  ParkedBuildPolicy policy;
  EXPECT_FALSE(policy.takeRetry());  // nothing was closed yet
  int retries = 0;
  for (int round = 0; round < 10; ++round) {
    ASSERT_TRUE(policy.shouldClose(parked())) << round;
    policy.closed(true);
    if (policy.takeRetry()) ++retries;
    EXPECT_FALSE(policy.takeRetry()) << "a failed retry must not start the next one";
  }
  EXPECT_EQ(retries, 2);
}

// The card is full: the page on screen was not saved, so drawing it builds the chapter and stops the radio
// again. Closing that build too would switch the radio off and on for ever.
TEST(ParkedBuildPolicy, AFailedSaveEndsTheClosing) {
  ParkedBuildPolicy policy;
  policy.closed(false);
  EXPECT_FALSE(policy.shouldClose(parked()));
  EXPECT_FALSE(policy.takeRetry());
  policy = {};  // another chapter or layout
  EXPECT_TRUE(policy.shouldClose(parked()));
}

namespace {
constexpr int SPINE = 4;
constexpr int CHUNK = SectionBuildPolicy::PAGES_PER_CHUNK;

SectionBuildPolicy opened() {
  SectionBuildPolicy policy;
  policy.opened();
  return policy;
}
}  // namespace

TEST(SectionBuildPolicy, AFailedBackgroundBuildStopsOnlyItsChapter) {
  SectionBuildPolicy policy = opened();
  EXPECT_FALSE(policy.givenUp(SPINE));
  policy.backgroundFailed(SPINE);
  policy.opened();  // the reader left and came back
  EXPECT_TRUE(policy.givenUp(SPINE));
  EXPECT_FALSE(policy.givenUp(SPINE + 1));
  EXPECT_TRUE(policy.mayLookAhead());
  policy.forget();
  EXPECT_FALSE(policy.givenUp(SPINE));
}

TEST(SectionBuildPolicy, AFailedExtensionStartCountsForThatSectionOnly) {
  SectionBuildPolicy policy = opened();
  policy.extensionStartFailed();
  EXPECT_TRUE(policy.givenUp(SPINE));
  EXPECT_FALSE(policy.backgroundFailedIn(SPINE));  // a build that is open goes on
  policy.opened();
  EXPECT_FALSE(policy.givenUp(SPINE));
}

TEST(SectionBuildPolicy, AfterAFailureNoPageMoreThanNeededIsLaidOut) {
  SectionBuildPolicy policy = opened();
  EXPECT_EQ(policy.pagesPerStep(SPINE, 10, 10), CHUNK);
  policy.openingFailed(SPINE);
  EXPECT_EQ(policy.pagesPerStep(SPINE, 10, 10), 1);
  EXPECT_EQ(policy.pagesPerStep(SPINE, 12, 10), 3);
  EXPECT_EQ(policy.pagesPerStep(SPINE, 90, 10), CHUNK);
  EXPECT_EQ(policy.pagesPerStep(SPINE, 3, 10), 1);
  EXPECT_FALSE(policy.givenUp(SPINE));  // the background build still runs
  EXPECT_EQ(policy.pagesPerStep(SPINE + 1, 10, 10), CHUNK);
  policy.forget();
  policy.backgroundFailed(SPINE);
  EXPECT_EQ(policy.pagesPerStep(SPINE, 10, 10), 1);
}

TEST(SectionBuildPolicy, AFailureAheadEndsLookingAheadUntilTheNextLayout) {
  SectionBuildPolicy policy = opened();
  policy.lookAheadFailed(SPINE);
  EXPECT_FALSE(policy.mayLookAhead());
  EXPECT_TRUE(policy.backgroundFailedIn(SPINE));
  policy.closed(/*pageSaved=*/true);
  EXPECT_TRUE(policy.mayLookAhead());
  EXPECT_FALSE(policy.takeRetry(SPINE + 1));
  EXPECT_TRUE(policy.takeRetry(SPINE));
  EXPECT_FALSE(policy.backgroundFailedIn(SPINE));
  EXPECT_FALSE(policy.takeRetry(SPINE));
}

TEST(SectionBuildPolicy, ALowHeapPausesTheBuildAndReleasesTheCachesOnce) {
  SectionBuildPolicy policy = opened();
  EXPECT_FALSE(policy.takeRelease(false));
  EXPECT_TRUE(policy.mayRun(false, 1000));
  EXPECT_FALSE(policy.paused());
  EXPECT_TRUE(policy.takeRelease(true));
  EXPECT_FALSE(policy.mayRun(true, 1000));
  EXPECT_TRUE(policy.paused());
  EXPECT_FALSE(policy.takeRelease(true));
  EXPECT_FALSE(policy.mayRun(true, 3999));
  EXPECT_FALSE(policy.stalled(3999));
  EXPECT_TRUE(policy.stalled(4000));
  EXPECT_TRUE(policy.mayRun(false, 4000));  // the pause is over
  EXPECT_TRUE(policy.takeRelease(true));
  EXPECT_FALSE(policy.mayRun(true, 5000));
  EXPECT_FALSE(policy.stalled(7999));
}

TEST(SectionBuildPolicy, ANewBuildDoesNotInheritThePause) {
  SectionBuildPolicy policy = opened();
  const auto pause = [&] {
    EXPECT_TRUE(policy.takeRelease(true));
    policy.mayRun(true, 1000);
  };
  pause();
  policy.suspended();
  pause();
  policy.opened();
  EXPECT_TRUE(policy.takeRelease(true));
  policy.mayRun(true, 9000);
  EXPECT_FALSE(policy.stalled(9001));
}

TEST(SectionBuildPolicy, ABuildThatKeepsStallingIsGivenUp) {
  SectionBuildPolicy policy = opened();
  for (int stall = 0; stall < 3; stall++) {
    EXPECT_FALSE(policy.givenUp(SPINE)) << stall;
    policy.takeRelease(true);
    policy.mayRun(true, 1000);
    policy.suspended();
    policy.suspendedForStall();
    EXPECT_FALSE(policy.paused());
  }
  EXPECT_TRUE(policy.givenUp(SPINE));
  policy.opened();
  EXPECT_FALSE(policy.givenUp(SPINE));
}
