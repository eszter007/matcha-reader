#include <UsedSpaceTracker.h>
#include <gtest/gtest.h>

namespace {

constexpr uint64_t MB = 1024 * 1024;

// The SD driver's cache: it counts the card on the first query and when its count is CACHE_MS old.
struct FakeDriver {
  uint64_t onCard = 0;
  uint64_t counted = 0;
  bool valid = false;
  uint32_t countedAt = 0;
  uint64_t query(const uint32_t now) {
    if (!valid || now - countedAt >= UsedSpaceTracker::CACHE_MS) {
      counted = onCard;
      valid = true;
      countedAt = now;
    }
    return counted;
  }
};

struct Card {
  FakeDriver driver;
  UsedSpaceTracker tracker;
  uint64_t used(const uint32_t now) {
    tracker.beforeQuery(now);
    return driver.query(now) + tracker.bytesNotCounted();
  }
  void write(const uint64_t bytes) {
    driver.onCard += bytes;
    tracker.noteWritten(bytes);
  }
};

TEST(UsedSpaceTrackerTest, WritesCountUntilTheDriverCountsAgain) {
  Card card;
  card.driver.onCard = 60 * MB;
  EXPECT_EQ(card.used(1000), 60 * MB);
  card.write(25 * MB);
  EXPECT_EQ(card.used(15000), 85 * MB);
  card.write(10 * MB);
  EXPECT_EQ(card.used(20999), 95 * MB);
  // The driver counts again and sees both writes; a millisecond later they are no longer added.
  EXPECT_GE(card.used(21000), 95 * MB);
  EXPECT_EQ(card.used(21001), 95 * MB);
  EXPECT_EQ(card.used(100000), 95 * MB);
}

TEST(UsedSpaceTrackerTest, TheDriverReadingTheClockLaterNeverHidesAWrite) {
  // The tracker counted at 0 and the driver at 1 ms. Twenty seconds on, the clock may tick
  // between the two again, or not.
  for (const uint32_t driverLag : {0u, 1u}) {
    Card card;
    card.tracker.beforeQuery(0);
    card.driver.query(1);
    card.write(MB);
    for (uint32_t now = 19990; now < 20010; now++) {
      card.tracker.beforeQuery(now);
      EXPECT_GE(card.driver.query(now + driverLag) + card.tracker.bytesNotCounted(), MB) << now;
    }
  }
}

TEST(UsedSpaceTrackerTest, ALongDownloadIsCountedOnce) {
  Card card;
  card.driver.onCard = 10 * MB;
  EXPECT_EQ(card.used(0), 10 * MB);
  card.write(25 * MB);  // finished 90 s later
  EXPECT_EQ(card.used(95000), 35 * MB);
}

TEST(UsedSpaceTrackerTest, WritesBeforeTheFirstQueryAreInTheFirstCount) {
  Card card;
  card.write(5 * MB);
  EXPECT_EQ(card.used(3000), 5 * MB);
}

TEST(UsedSpaceTrackerTest, TheClockWrappingAroundCountsAgain) {
  Card card;
  EXPECT_EQ(card.used(UINT32_MAX - 100), 0u);
  card.write(MB);
  EXPECT_EQ(card.used(50), MB);
  EXPECT_EQ(card.used(UsedSpaceTracker::CACHE_MS + 1), MB);
}

}  // namespace
