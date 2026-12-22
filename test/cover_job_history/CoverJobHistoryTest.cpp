#include <gtest/gtest.h>

#include <string>

#include "components/CoverJobHistory.h"

TEST(CoverJobHistory, RemembersABookWithoutACover) {
  CoverJobHistory history;
  EXPECT_FALSE(history.coverless("/a.epub"));
  history.record("/a.epub", /*hasThumb=*/false, /*coverKnownAbsent=*/true);
  EXPECT_TRUE(history.coverless("/a.epub"));
  // Not a failure: the Library still has to record the verdict in its index.
  EXPECT_FALSE(history.failed("/a.epub"));
  EXPECT_FALSE(history.coverless("/b.epub"));
}

TEST(CoverJobHistory, RemembersAFailedJob) {
  CoverJobHistory history;
  history.record("/a.epub", false, false);
  EXPECT_TRUE(history.failed("/a.epub"));
  EXPECT_FALSE(history.coverless("/a.epub"));
  // The latest outcome counts, in the same slot.
  history.record("/a.epub", false, true);
  EXPECT_FALSE(history.failed("/a.epub"));
  EXPECT_TRUE(history.coverless("/a.epub"));
}

TEST(CoverJobHistory, AThumbnailClearsTheEntry) {
  CoverJobHistory history;
  history.record("/a.epub", false, true);
  history.record("/a.epub", true, false);
  EXPECT_FALSE(history.coverless("/a.epub"));
}

TEST(CoverJobHistory, AReplacedFileGetsANewJob) {
  CoverJobHistory history;
  history.record("/a.epub", false, true);
  history.record("/b.epub", false, false);
  history.forget("/a.epub");
  history.forget("/c.epub");
  EXPECT_FALSE(history.coverless("/a.epub"));
  EXPECT_TRUE(history.failed("/b.epub"));
}

TEST(CoverJobHistory, KeepsTheLatestSixteen) {
  CoverJobHistory history;
  for (int i = 0; i < 17; i++) history.record("/" + std::to_string(i), false, false);
  EXPECT_FALSE(history.failed("/0"));
  for (int i = 1; i < 17; i++) EXPECT_TRUE(history.failed("/" + std::to_string(i)));
}
