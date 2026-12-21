#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "FakeHash.h"
#include "RecentBooksStore.h"
#include "util/BookProgress.h"
#include "util/BookWalk.h"
#include "util/BookmarkUtil.h"
#include "util/RenameWithState.h"

namespace {

class BookWalkTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fakeRecentBooks.moved.clear();
  }
};

}  // namespace

TEST_F(BookWalkTest, AStartPathThatDoesNotOpenIsACutWalk) {
  fake::add("/f/a.epub");
  bool cutShort = false;
  int books = 0;
  fake::failOpenPath = "/f";
  bookwalk::forEachBook(
      "/f", 0,
      [&](const std::string&) {
        ++books;
        return true;
      },
      &cutShort);
  EXPECT_TRUE(cutShort);
  EXPECT_EQ(books, 0);

  cutShort = false;
  bookwalk::forEachBook(
      "/missing", 0,
      [&](const std::string&) {
        ++books;
        return true;
      },
      &cutShort);
  EXPECT_FALSE(cutShort);
}

TEST_F(BookWalkTest, ARenameMovesEveryBooksState) {
  fake::add("/f/a.epub");
  fake::add("/f/b.epub");
  fake::add(bookCachePath("/f/a.epub") + "/progress.bin");
  fake::add(BookmarkUtil::getBookmarkPath("/f/b.epub"), "{}");
  ASSERT_TRUE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists("/g/a.epub"));
  EXPECT_TRUE(Storage.exists((bookCachePath("/g/a.epub") + "/progress.bin").c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/g/b.epub").c_str()));
  EXPECT_FALSE(Storage.exists(bookCachePath("/f/a.epub").c_str()));
  EXPECT_EQ(fakeRecentBooks.moved.size(), 2u);
}

TEST_F(BookWalkTest, ARenameWithACutWalkMovesNothing) {
  fake::add("/f/a.epub");
  fake::add("/f/b.epub");
  fake::add(bookCachePath("/f/a.epub") + "/progress.bin");
  fake::add(bookCachePath("/f/b.epub") + "/progress.bin");
  fake::cutListingPath = "/f";
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists("/f/b.epub"));
  EXPECT_FALSE(Storage.exists("/g"));
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/a.epub") + "/progress.bin").c_str()));
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/b.epub") + "/progress.bin").c_str()));
}

TEST_F(BookWalkTest, ARenameWhosePathDoesNotOpenMovesNothing) {
  fake::add("/f/a.epub");
  fake::add(bookCachePath("/f/a.epub") + "/progress.bin");
  fake::failOpenPath = "/f";
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists("/f/a.epub"));
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/a.epub") + "/progress.bin").c_str()));
}

TEST_F(BookWalkTest, AFailedStateMoveIsRolledBack) {
  fake::add("/f/a.epub");
  fake::add("/f/b.epub");
  fake::add(bookCachePath("/f/a.epub") + "/progress.bin");
  fake::add(bookCachePath("/f/b.epub") + "/progress.bin");
  fake::add(bookCachePath("/g/b.epub") + "/other.bin");  // b's new cache folder is taken
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists("/f/a.epub"));
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/a.epub") + "/progress.bin").c_str()));
  EXPECT_FALSE(Storage.exists(bookCachePath("/g/a.epub").c_str()));
  EXPECT_TRUE(Storage.exists((bookCachePath("/g/b.epub") + "/other.bin").c_str()));
}
