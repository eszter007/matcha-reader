#include <gtest/gtest.h>

#include <limits>

#include "PageRest.h"

namespace {
constexpr unsigned long REST_MS = 1500;
constexpr PageRest drawnAt(const unsigned long ms) { return {false, false, ms}; }
}  // namespace

TEST(PageRest, StartsWhenTheTimeSinceTheLastPageIsFull) {
  EXPECT_FALSE(drawnAt(1000).lastedFor(REST_MS, 2499));
  EXPECT_TRUE(drawnAt(1000).lastedFor(REST_MS, 2500));
}

TEST(PageRest, NeedsADrawnPage) { EXPECT_FALSE(PageRest{}.lastedFor(REST_MS, 60000)); }

TEST(PageRest, WaitsForALayoutAndForAnOverlay) {
  EXPECT_FALSE((PageRest{true, false, 1000}.lastedFor(REST_MS, 60000)));
  EXPECT_FALSE((PageRest{false, true, 1000}.lastedFor(REST_MS, 60000)));
}

TEST(PageRest, CountsAcrossTheMillisWrap) {
  const PageRest rest = drawnAt(std::numeric_limits<unsigned long>::max() - 99);
  EXPECT_FALSE(rest.lastedFor(REST_MS, 1399));
  EXPECT_TRUE(rest.lastedFor(REST_MS, 1400));
}
