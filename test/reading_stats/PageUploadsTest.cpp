// The page numbers sent to the sync server: every reader of an account uploads under one device id, and the
// server keeps the highest number, so each reader has to add to what the server has, each page once.
#include <HalStorage.h>
#include <SdSystemDir.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>

#include "stats/PageUploads.h"
#include "test/ScopedTempDir.h"

namespace {
constexpr uint32_t ACCOUNT = 0x1234;
constexpr uint32_t BOOK = 0xABCD;

class PageUploadsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    useCard(first);
    HalFileTest::reset();
  }
  void useCard(const ScopedTempDir& card) {
    testRoot() = card.path().string();
    std::filesystem::create_directories(testRoot() + "/system");
  }

  enum class Lost { Nothing, Request, Answer, NeverSent };
  // One sync of a reader whose card counted `own` pages, as statsSync::run() does it.
  void sync(const uint32_t own, const Lost lost = Lost::Nothing, const uint32_t key = PageUploads::OVERALL,
            const uint32_t account = ACCOUNT) {
    PageUploads pages;
    ASSERT_TRUE(pages.load(account, 1));
    if (pages.pending(key, own)) {
      pages.prepare(key, own, server);
      ASSERT_TRUE(pages.save());
    }
    if (lost == Lost::NeverSent) {  // refused, or an earlier request failed
      pages.withdrawExcept(nullptr, 0);
      EXPECT_TRUE(pages.changed());
      ASSERT_TRUE(pages.save());
      return;
    }
    if (lost == Lost::Request) {
      pages.withdrawExcept(&key, 1);
      EXPECT_FALSE(pages.changed());
      return;
    }
    server = std::max(server, pages.total(key));
    if (lost == Lost::Answer) return;
    pages.confirm(key);
    if (pages.changed()) {
      ASSERT_TRUE(pages.save());
    }
  }

  ScopedTempDir first;
  ScopedTempDir second;
  uint32_t server = 0;
};
}  // namespace

TEST_F(PageUploadsTest, OneReaderSendsItsOwnCount) {
  sync(0);
  EXPECT_EQ(server, 0u);
  sync(10);
  EXPECT_EQ(server, 10u);
  sync(10);
  EXPECT_EQ(server, 10u);
  sync(25);
  EXPECT_EQ(server, 25u);
}

TEST_F(PageUploadsTest, TwoReadersTakingTurnsBothCount) {
  sync(100);
  useCard(second);
  sync(50);
  EXPECT_EQ(server, 150u);
  useCard(first);
  sync(110);  // its own count is below the server's number
  EXPECT_EQ(server, 160u);
  useCard(second);
  sync(51);
  EXPECT_EQ(server, 161u);
}

TEST_F(PageUploadsTest, ANewCardAddsToTheAccount) {
  server = 9120;
  sync(0);
  EXPECT_EQ(server, 9120u);
  sync(3);
  EXPECT_EQ(server, 9123u);
}

TEST_F(PageUploadsTest, ALostAnswerDoesNotCountTwice) {
  server = 40;
  sync(10, Lost::Answer);
  EXPECT_EQ(server, 50u);
  sync(10, Lost::Answer);
  sync(10);
  EXPECT_EQ(server, 50u);
  sync(12);
  EXPECT_EQ(server, 52u);
}

TEST_F(PageUploadsTest, ALostRequestIsSentAgain) {
  server = 40;
  sync(10, Lost::Request);
  EXPECT_EQ(server, 40u);
  sync(15);
  EXPECT_EQ(server, 55u);
}

// Another reader passing the number in between must not make the unsent pages count as received.
TEST_F(PageUploadsTest, AnUploadNeverSentCountsLaterDespiteAnotherReader) {
  server = 100;
  sync(10, Lost::NeverSent);
  EXPECT_EQ(server, 100u);
  useCard(second);
  sync(50);
  EXPECT_EQ(server, 150u);
  useCard(first);
  sync(10);
  EXPECT_EQ(server, 160u);
}

// A book merged into another without its stats: the server answers for the other copy.
TEST_F(PageUploadsTest, ALowerAnswerThanConfirmedDoesNotLosePages) {
  sync(10, Lost::Nothing, BOOK);
  server = 0;
  sync(15, Lost::Nothing, BOOK);
  EXPECT_EQ(server, 15u);
}

TEST_F(PageUploadsTest, OnlyThisSyncsOpenNumbersAreWithdrawn) {
  sync(10, Lost::Answer, BOOK);  // open from an earlier sync
  PageUploads pages;
  ASSERT_TRUE(pages.load(ACCOUNT, 4));
  pages.prepare(1, 5, 0);
  pages.prepare(2, 6, 0);
  pages.prepare(1, 7, 0);  // prepared again: counted once
  pages.prepare(3, 8, 0);
  pages.confirm(1);
  const uint32_t open = 2;
  pages.withdrawExcept(&open, 1);
  EXPECT_EQ(pages.total(BOOK), 10u);
  EXPECT_EQ(pages.total(1), 7u);
  EXPECT_EQ(pages.total(2), 6u);
  EXPECT_EQ(pages.total(3), 0u);
}

TEST_F(PageUploadsTest, ResetStatsStartOverOnTopOfTheAccount) {
  sync(30);
  sync(4);
  EXPECT_EQ(server, 34u);
  sync(6);
  EXPECT_EQ(server, 36u);
}

TEST_F(PageUploadsTest, AnotherAccountGetsItsOwnTotal) {
  sync(30);
  const uint32_t home = server;
  server = 5;
  sync(30, Lost::Nothing, PageUploads::OVERALL, ACCOUNT + 1);
  EXPECT_EQ(server, 35u);
  server = home;
  sync(31);
  EXPECT_EQ(server, 31u) << "back on the first account only the new page is added";
}

TEST_F(PageUploadsTest, BooksAreCountedApart) {
  sync(30);
  server = 7;
  sync(5, Lost::Nothing, BOOK);
  EXPECT_EQ(server, 12u);
  PageUploads pages;
  ASSERT_TRUE(pages.load(ACCOUNT, 1));
  EXPECT_EQ(pages.total(PageUploads::OVERALL), 30u);
  EXPECT_EQ(pages.total(BOOK), 12u);
  EXPECT_EQ(pages.total(BOOK + 1), 0u);
}

// Two files of one name are one book to the server, each with a count of its own on the card.
TEST_F(PageUploadsTest, TwoCopiesOfABookAddUpOnce) {
  sync(200, Lost::Nothing, BOOK);
  for (int i = 0; i < 3; i++) {
    sync(10, Lost::Nothing, BOOK + 1);
    sync(200, Lost::Nothing, BOOK);
    EXPECT_EQ(server, 210u);
  }
  sync(203, Lost::Nothing, BOOK);
  EXPECT_EQ(server, 213u);
}

TEST_F(PageUploadsTest, AnUnansweredCopyIsKnownUntilItIsSettled) {
  const auto unanswered = [](const uint32_t key) {
    PageUploads pages;
    EXPECT_TRUE(pages.load(ACCOUNT, 1));
    return pages.unanswered(key);
  };
  sync(10, Lost::NeverSent, BOOK);
  EXPECT_FALSE(unanswered(BOOK));
  sync(20, Lost::Nothing, BOOK + 1);  // the other copy may go in between
  EXPECT_EQ(server, 20u);
  sync(11, Lost::Request, BOOK);
  EXPECT_TRUE(unanswered(BOOK));
  EXPECT_FALSE(unanswered(BOOK + 1));
  sync(11, Lost::Nothing, BOOK);
  EXPECT_FALSE(unanswered(BOOK));
  EXPECT_EQ(server, 31u);
}

TEST_F(PageUploadsTest, AFullFileDropsTheBookUnusedForLongest) {
  PageUploads pages;
  ASSERT_TRUE(pages.load(ACCOUNT, PageUploads::MAX_MARKS + 1));
  pages.prepare(PageUploads::OVERALL, 1, 0);
  for (uint32_t key = 1; key < PageUploads::MAX_MARKS; key++) pages.prepare(key, key, 0);
  pages.prepare(1, 9, 0);     // used again
  pages.prepare(5000, 8, 0);  // one too many
  ASSERT_TRUE(pages.save());
  PageUploads read;
  ASSERT_TRUE(read.load(ACCOUNT, 1));
  EXPECT_EQ(read.total(PageUploads::OVERALL), 1u);
  EXPECT_EQ(read.total(1), 9u);
  EXPECT_EQ(read.total(2), 0u);
  EXPECT_EQ(read.total(3), 3u);
  EXPECT_EQ(read.total(5000), 8u);
}

TEST_F(PageUploadsTest, ACardErrorSendsNothingNew) {
  sync(30);
  HalFileTest::readsUntilFailure = 1;  // the version reads, the first mark does not
  PageUploads pages;
  EXPECT_FALSE(pages.load(ACCOUNT, 1));
  EXPECT_EQ(pages.total(PageUploads::OVERALL), 0u);
}

TEST_F(PageUploadsTest, ADamagedFileStartsOver) {
  const std::string file = testRoot() + sdsystem::path("stats_pages_00001234.bin");
  sync(30);
  ASSERT_TRUE(std::filesystem::exists(file));
  std::filesystem::resize_file(file, 0);
  PageUploads pages;
  EXPECT_TRUE(pages.load(ACCOUNT, 1));
  EXPECT_TRUE(pages.pending(PageUploads::OVERALL, 30));
}
