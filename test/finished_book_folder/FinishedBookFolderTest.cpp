#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "ClippingStore.h"
#include "CrossPointState.h"
#include "RecentBooksStore.h"
#include "sync/SyncEngine.h"
#include "util/BookInsights.h"
#include "util/BookProgress.h"
#include "util/BookmarkUtil.h"
#include "util/FinishedBookFolder.h"
#include "util/MangaBookmarks.h"

namespace {

const std::string SRC = "/Books/a.epub";
const std::string DST = "/read/a.epub";
const std::string CACHE = bookCachePath(SRC, SRC);
const std::string NEW_CACHE = bookCachePath(DST, DST);

bool exists(const std::string& path) { return Storage.exists(path.c_str()); }

class FinishedBookFolderTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    APP_STATE = {};
    mangabookmarks::copiesFor.clear();
    mangabookmarks::copied = true;
    RECENT_BOOKS = {};
    syncEngine::sleepBook.clear();
    bookinsights::insightsPath.clear();
    fake::add(SRC);
    fake::add(SRC + ".key");
    fake::add(SRC + ".meta.json");
    fake::add(CACHE + "/progress.bin");
    fake::add(BookmarkUtil::getBookmarkPath(SRC));
    APP_STATE.openEpubPath = SRC;
  }

  static void expectAllStayed() {
    EXPECT_TRUE(exists(SRC) && exists(SRC + ".key") && exists(SRC + ".meta.json"));
    EXPECT_FALSE(exists(DST) || exists(DST + ".key") || exists(DST + ".meta.json"));
    EXPECT_TRUE(exists(CACHE + "/progress.bin") && exists(BookmarkUtil::getBookmarkPath(SRC)));
    EXPECT_EQ(RECENT_BOOKS.updates, 0);
    EXPECT_EQ(APP_STATE.openEpubPath, SRC);
    EXPECT_TRUE(syncEngine::sleepBook.empty() && bookinsights::insightsPath.empty());
  }
};

TEST_F(FinishedBookFolderTest, OnlyPathsInsideTheFolderCount) {
  EXPECT_TRUE(finishedbooks::isInside("/read/a.epub"));
  EXPECT_TRUE(finishedbooks::isInside("/read/sub/a.epub"));
  EXPECT_FALSE(finishedbooks::isInside("/read"));
  EXPECT_FALSE(finishedbooks::isInside("/reading/a.epub"));
  EXPECT_FALSE(finishedbooks::isInside("/Books/read/a.epub"));
}

TEST_F(FinishedBookFolderTest, FindsAFreeName) {
  EXPECT_EQ(finishedbooks::freePathFor(SRC), DST);
  EXPECT_TRUE(exists("/read"));
  fake::add(DST);
  EXPECT_EQ(finishedbooks::freePathFor(SRC), "/read/a (2).epub");
  fake::add("/read/a (2).epub");
  EXPECT_EQ(finishedbooks::freePathFor(SRC), "/read/a (3).epub");
}

TEST_F(FinishedBookFolderTest, KeepsBookmarksThatOtherVolumesStillRead) {
  mangabookmarks::copied = false;
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_EQ(mangabookmarks::copiesFor, SRC);
  EXPECT_TRUE(exists(DST) && exists(BookmarkUtil::getBookmarkPath(SRC)));
}

TEST_F(FinishedBookFolderTest, MovesTheBookWithItsStateAndRepointsTheStores) {
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(exists(DST) && exists(DST + ".key") && exists(DST + ".meta.json"));
  EXPECT_FALSE(exists(SRC) || exists(SRC + ".key") || exists(SRC + ".meta.json"));
  EXPECT_TRUE(exists(NEW_CACHE + "/progress.bin") && exists(BookmarkUtil::getBookmarkPath(DST)));
  EXPECT_FALSE(exists(CACHE) || exists(BookmarkUtil::getBookmarkPath(SRC)));
  EXPECT_EQ(RECENT_BOOKS.oldPath, SRC);
  EXPECT_EQ(RECENT_BOOKS.newPath, DST);
  EXPECT_EQ(RECENT_BOOKS.oldCache, CACHE);
  EXPECT_EQ(RECENT_BOOKS.newCache, NEW_CACHE);
  EXPECT_EQ(APP_STATE.openEpubPath, DST);
  EXPECT_EQ(APP_STATE.saves, 1);
  EXPECT_EQ(syncEngine::sleepBook, DST);
  EXPECT_EQ(bookinsights::insightsPath, DST);
}

TEST_F(FinishedBookFolderTest, LeavesTheResumeBookAloneWhenItIsAnother) {
  APP_STATE.openEpubPath = "/Books/b.epub";
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_EQ(APP_STATE.openEpubPath, "/Books/b.epub");
  EXPECT_EQ(APP_STATE.saves, 0);
}

TEST_F(FinishedBookFolderTest, NeverReplacesABookAlreadyThere) {
  fake::add(DST, "other");
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(exists(SRC));
  EXPECT_EQ(fake::files[DST]->bytes.size(), 5u);
  EXPECT_EQ(RECENT_BOOKS.updates, 0);
}

TEST_F(FinishedBookFolderTest, StaysWhenTheBookCannotBeMoved) {
  fake::failRename = 2;  // .key, .meta.json, then the book
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(fake::failureTriggered);
  expectAllStayed();
}

TEST_F(FinishedBookFolderTest, PutsEarlierSidecarsBackWhenOneCannotBeMoved) {
  fake::failRename = 1;  // .key, then .meta.json
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(fake::failureTriggered);
  expectAllStayed();
}

// Whichever rename fails, the clippings and sidecars are where the book is.
TEST_F(FinishedBookFolderTest, ClippingsStayWithTheBookWhenARenameFails) {
  for (int failAt = 0; failAt < 6; failAt++) {
    SetUp();
    ASSERT_TRUE(CLIPPINGS.loadForBook(SRC, "Book", "Author", "epub"));
    ASSERT_EQ(CLIPPINGS.addClipping(0, 0, 0, 1, 0, 0, 1, "Chapter", 0, "text", 1, 0, 3),
              ClippingStore::AddResult::Added);
    CLIPPINGS.unload();
    fake::failRename = failAt;
    finishedbooks::move(SRC, DST, CACHE);
    EXPECT_TRUE(fake::failureTriggered) << failAt;
    const std::string& book = exists(SRC) ? SRC : DST;
    EXPECT_TRUE(exists(book + ".key") && exists(book + ".meta.json")) << failAt;
    ASSERT_TRUE(CLIPPINGS.loadForBook(book, "Book", "Author", "epub"));
    EXPECT_EQ(CLIPPINGS.clippingCount(), 1u) << failAt << " " << book;
    CLIPPINGS.unload();
  }
}

TEST_F(FinishedBookFolderTest, AStraySidecarInTheFolderIsNotTakenAlong) {
  fake::add(DST + ".rights");  // left there by another book; this one has none
  fake::failRename = 2;
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(exists(SRC) && exists(DST + ".rights"));
  EXPECT_FALSE(exists(SRC + ".rights"));
}

TEST_F(FinishedBookFolderTest, KeepsTheOldCacheWhenItCannotBeRenamed) {
  fake::failRename = 3;  // .key, .meta.json, the book, then the cache
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(fake::failureTriggered);
  EXPECT_TRUE(exists(DST) && exists(CACHE + "/progress.bin"));
  EXPECT_EQ(RECENT_BOOKS.newCache, CACHE);
  EXPECT_TRUE(exists(BookmarkUtil::getBookmarkPath(DST)));
  EXPECT_EQ(APP_STATE.openEpubPath, DST);
}

TEST_F(FinishedBookFolderTest, NeverReplacesBookmarksAlreadyThere) {
  fake::add(BookmarkUtil::getBookmarkPath(DST), "others");
  finishedbooks::move(SRC, DST, CACHE);
  EXPECT_TRUE(exists(DST) && exists(BookmarkUtil::getBookmarkPath(SRC)));
  EXPECT_EQ(fake::files[BookmarkUtil::getBookmarkPath(DST)]->bytes.size(), 6u);
  EXPECT_EQ(RECENT_BOOKS.updates, 1);
}

}  // namespace
