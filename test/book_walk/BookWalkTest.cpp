#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "ClippingStore.h"
#include "FakeHash.h"
#include "KOReaderSyncClient.h"
#include "RecentBooksStore.h"
#include "SdSystemDir.h"
#include "stats/StatsSync.h"
#include "util/BookProgress.h"
#include "util/BookWalk.h"
#include "util/BookmarkUtil.h"
#include "util/RemoteProgress.h"
#include "util/RenameWithState.h"
#include "util/SyncedPosition.h"

namespace {

uint32_t feedKey(const std::string& path) {
  const std::string hex = fakeHashHex(fakeBaseName(path));
  return remoteProgress::keyOf(hex.data(), hex.size());
}

void serve(const std::string& path, const char* progress, const float percentage) {
  fake::serverProgress[fakeHashHex(fakeBaseName(path))] = {progress, percentage};
}

// What the reader would offer on open: empty when nothing is to be offered.
std::string offered(const std::string& path) {
  syncedPosition::Position position;
  return syncedPosition::load(path, position) ? position.progress : std::string();
}

// One sync's progress side: the feed's changes, then the walk of the card.
// One sync: the feed names `changedBooks` at `percent`, then the walk fetches.
bool sync(std::initializer_list<std::string> changedBooks, const int percent = 50) {
  remoteProgress::Feed feed;
  EXPECT_TRUE(feed.begin(statsSync::accountKey()));
  for (const auto& path : changedBooks) EXPECT_TRUE(feed.set(feedKey(path), percent));
  if (changedBooks.size() > 0) {
    feed.advance(feed.cursor() + 1);
    EXPECT_TRUE(feed.keepChanges() && feed.save());
  }
  const bool complete = syncedPosition::fetchAhead(feed);
  feed.walkEnded(complete);
  return complete;
}

const std::string KEPT_CHANGES = sdsystem::path("remote_progress.chg");

class BookWalkTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::serverProgress.clear();
    fake::progressRequests = 0;
    fake::ownProgress.clear();
    fakeRecentBooks.moved.clear();
  }
};

}  // namespace

TEST_F(BookWalkTest, ABookMissedByACutWalkIsRefreshedByTheNextSync) {
  const std::string seen = "/c/a.epub";
  const std::string missed = "/c/b.epub";
  fake::add(seen);
  fake::add(missed);
  serve(missed, "old", 0.3f);
  ASSERT_TRUE(sync({missed}));
  ASSERT_EQ(offered(missed), "old");

  // Both move on elsewhere; the walk of /c ends after its first book.
  serve(seen, "new-a", 0.5f);
  serve(missed, "new-b", 0.5f);
  fake::cutListingPath = "/c";
  EXPECT_FALSE(sync({seen, missed}));
  EXPECT_EQ(offered(seen), "new-a");
  EXPECT_EQ(offered(missed), "old");
  EXPECT_TRUE(Storage.exists(KEPT_CHANGES.c_str()));

  // Declined on open before the next sync, which has no new changes and walks the whole card.
  syncedPosition::dismiss(seen);
  fake::cutListingPath.clear();
  EXPECT_TRUE(sync({}));
  EXPECT_EQ(offered(missed), "new-b");
  EXPECT_EQ(offered(seen), "");  // the same position again: still declined
  EXPECT_FALSE(Storage.exists(KEPT_CHANGES.c_str()));
}

// The card can refuse the last sector on close: the index before stays.
TEST_F(BookWalkTest, AnIndexThatDoesNotCloseDoesNotReplaceTheOldOne) {
  ASSERT_TRUE(remoteProgress::markRead("/f/a.epub"));
  const std::string index = sdsystem::path("remote_progress.idx");
  const auto before = fake::files.at(index)->bytes;
  fake::failClosePath = index + ".tmp";
  EXPECT_FALSE(remoteProgress::markRead("/f/b.epub"));
  EXPECT_EQ(fake::files.at(index)->bytes, before);
  EXPECT_FALSE(Storage.exists((index + ".tmp").c_str()));
}

// What the card refuses leaves the old position whole; it is stale, and the next sync fetches it again.
TEST_F(BookWalkTest, APositionThatIsNotSavedKeepsTheOldOneWhole) {
  const std::string book = "/c/a.epub";
  const std::string file = bookCachePath(book) + "/synced.bin";
  fake::add(book);
  for (std::string* fault : {&fake::failWritePath, &fake::failClosePath, &fake::failRenameFrom}) {
    serve(book, "old", 0.3f);
    ASSERT_TRUE(sync({book}));
    const auto before = fake::files.at(file)->bytes;
    serve(book, "new", 0.5f);
    *fault = file + ".tmp";
    EXPECT_TRUE(sync({book}));
    fault->clear();
    ASSERT_TRUE(Storage.exists(file.c_str()));
    EXPECT_EQ(fake::files.at(file)->bytes.size(), before.size());
    EXPECT_EQ(offered(book), "");
    EXPECT_FALSE(Storage.exists((file + ".tmp").c_str()));
    EXPECT_TRUE(sync({}));
    EXPECT_EQ(offered(book), "new");
  }
}

TEST_F(BookWalkTest, KeptChangesThatAreNotSavedStayAsTheyWere) {
  remoteProgress::Feed first;
  ASSERT_TRUE(first.begin(statsSync::accountKey()));
  ASSERT_TRUE(first.set(feedKey("/c/a.epub"), 50) && first.keepChanges());
  const auto before = fake::files.at(KEPT_CHANGES)->bytes;
  for (std::string* fault : {&fake::failWritePath, &fake::failClosePath, &fake::failRenameFrom}) {
    remoteProgress::Feed next;
    ASSERT_TRUE(next.begin(statsSync::accountKey()));
    ASSERT_TRUE(next.set(feedKey("/c/b.epub"), 50));
    *fault = KEPT_CHANGES + ".tmp";
    EXPECT_FALSE(next.keepChanges());
    fault->clear();
    EXPECT_EQ(fake::files.at(KEPT_CHANGES)->bytes, before);
  }
}

// Power lost between the two renames of a save.
TEST_F(BookWalkTest, KeptChangesSurviveAPowerCutAndLeaveNoBackup) {
  remoteProgress::Feed first;
  ASSERT_TRUE(first.begin(statsSync::accountKey()));
  ASSERT_TRUE(first.set(feedKey("/c/a.epub"), 50) && first.keepChanges());
  const std::string backup = KEPT_CHANGES + ".bak";
  ASSERT_TRUE(Storage.rename(KEPT_CHANGES.c_str(), backup.c_str()));
  remoteProgress::Feed next;
  ASSERT_TRUE(next.begin(statsSync::accountKey()));
  EXPECT_TRUE(next.changed("/c/a.epub"));
  EXPECT_FALSE(next.changed("/c/b.epub"));
  fake::add(backup, "old");  // as after a cut before the backup was removed
  next.walkEnded(true);
  EXPECT_FALSE(Storage.exists(KEPT_CHANGES.c_str()));
  EXPECT_FALSE(Storage.exists(backup.c_str()));
}

TEST_F(BookWalkTest, ADeclinedOfferStaysDeclinedWhenAFetchFails) {
  const std::string book = "/c/a.epub";
  fake::add(book);
  serve(book, "p1", 0.5f);
  ASSERT_TRUE(sync({book}));
  ASSERT_EQ(offered(book), "p1");
  syncedPosition::dismiss(book);

  // The server's record changes but cannot be fetched now: the old position is stale, not offered.
  fake::serverProgress.clear();
  EXPECT_TRUE(sync({book}));
  EXPECT_EQ(offered(book), "");

  // Fetched again: the same position, still declined.
  serve(book, "p1", 0.5f);
  EXPECT_TRUE(sync({}));
  EXPECT_EQ(offered(book), "");
}

TEST_F(BookWalkTest, KeptChangesThatDoNotOpenCountEveryBookAsChanged) {
  const std::string book = "/c/a.epub";
  fake::add(book);
  serve(book, "old", 0.3f);
  ASSERT_TRUE(sync({book}));
  serve(book, "new", 0.5f);
  fake::add(KEPT_CHANGES, std::string(9, '\0'));
  fake::failOpenPath = KEPT_CHANGES;
  EXPECT_TRUE(sync({}));
  EXPECT_EQ(offered(book), "new");
}

TEST_F(BookWalkTest, ABookThatIsNoLongerAheadIsNotOfferedTheOldPosition) {
  const std::string book = "/c/a.epub";
  fake::add(book);
  serve(book, "p1", 0.5f);
  ASSERT_TRUE(sync({book}));
  ASSERT_EQ(offered(book), "p1");
  // Finished on the other device: the feed says 100, and the old position is no longer offered.
  EXPECT_TRUE(sync({book}, 100));
  EXPECT_EQ(offered(book), "");
}

TEST_F(BookWalkTest, AStaleRecordIsNotOffered) {
  const std::string book = "/c/a.epub";
  fake::add(book);
  serve(book, "p1", 0.5f);
  ASSERT_TRUE(sync({book}));
  fake::serverProgress.clear();
  EXPECT_TRUE(sync({book}));
  EXPECT_EQ(offered(book), "");
  serve(book, "p2", 0.6f);
  EXPECT_TRUE(sync({}));
  EXPECT_EQ(offered(book), "p2");
}

TEST_F(BookWalkTest, DamagedKeptChangesCountEveryBookAsChanged) {
  const std::string book = "/c/a.epub";
  fake::add(book);
  serve(book, "old", 0.3f);
  ASSERT_TRUE(sync({book}));
  serve(book, "new", 0.5f);
  fake::add(KEPT_CHANGES, "x");
  EXPECT_TRUE(sync({}));
  EXPECT_EQ(offered(book), "new");
  EXPECT_FALSE(Storage.exists(KEPT_CHANGES.c_str()));
}

TEST_F(BookWalkTest, KeptChangesAreLetGoAfterRepeatedCutWalks) {
  fake::add("/c/a.epub");
  fake::add("/c/b.epub");
  fake::cutListingPath = "/c";
  for (int walk = 1; walk < remoteProgress::Feed::MAX_CUT_WALKS; walk++) {
    EXPECT_FALSE(
        sync(walk == 1 ? std::initializer_list<std::string>{"/c/b.epub"} : std::initializer_list<std::string>{}));
    EXPECT_TRUE(Storage.exists(KEPT_CHANGES.c_str()));
  }
  EXPECT_FALSE(sync({}));
  EXPECT_FALSE(Storage.exists(KEPT_CHANGES.c_str()));
}

TEST_F(BookWalkTest, KeptChangesOfAnotherAccountAreNotUsed) {
  const std::string book = "/c/a.epub";
  fake::add(book);
  serve(book, "old", 0.3f);
  ASSERT_TRUE(sync({book}));
  serve(book, "new", 0.5f);
  remoteProgress::Feed other;
  ASSERT_TRUE(other.begin(statsSync::accountKey() + 1));
  ASSERT_TRUE(other.set(feedKey(book), 50) && other.keepChanges());
  EXPECT_TRUE(sync({}));
  EXPECT_EQ(offered(book), "old");
}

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
  fake::add(bookCachePath("/g/a.epub") + "/other.bin");  // left by a deleted book
  fake::failRenameFrom = bookCachePath("/f/b.epub");
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists("/f/a.epub"));
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/a.epub") + "/progress.bin").c_str()));
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/b.epub") + "/progress.bin").c_str()));
  EXPECT_TRUE(Storage.exists((bookCachePath("/g/a.epub") + "/other.bin").c_str()));
}

TEST_F(BookWalkTest, BookmarksOfAnotherBookDoNotGiveWay) {
  fake::add("/f/b.epub");
  fake::add("/g/b.xtc");
  fake::add(BookmarkUtil::getBookmarkPath("/f/b.epub"), "epub");
  fake::add(BookmarkUtil::getBookmarkPath("/g/b.epub"), "xtc");  // on the device both books at /g/b use it
  EXPECT_FALSE(renamestate::renamePathWithState("/f/b.epub", "/g/b.epub", "TEST"));
  EXPECT_TRUE(Storage.exists("/f/b.epub"));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/b.epub").c_str()));
}

TEST_F(BookWalkTest, ARollbackLeavesStateThatItDidNotMove) {
  fake::add("/f/a.epub");  // no bookmarks of its own
  fake::add(BookmarkUtil::getBookmarkPath("/g/a.epub"), "another book's");
  fake::failRenameFrom = "/f";
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/g/a.epub").c_str()));
  EXPECT_FALSE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/a.epub").c_str()));
}

TEST_F(BookWalkTest, ARollbackCutShortStillPutsBackTheBooksItReaches) {
  for (const char* book : {"/f/s1/a.epub", "/f/s1/b.epub", "/f/s2/c.epub"}) fake::add(book);
  fake::add(bookCachePath("/f/s2/c.epub") + "/progress.bin");
  fake::failRenameFrom = "/f";
  fake::onMoveBook = [] { fake::cutListingPath = "/f/s1"; };
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  fake::onMoveBook = nullptr;
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/s2/c.epub") + "/progress.bin").c_str()));
}

TEST_F(BookWalkTest, AMoveReplacesABookOnlyWhenItSucceeds) {
  fake::add("/f/a.epub", "new");
  fake::add("/g/a.epub", "old");
  fake::add(bookCachePath("/f/a.epub") + "/progress.bin", "new");
  fake::add(bookCachePath("/g/a.epub") + "/progress.bin", "old");
  const auto bookAndPosition = [](const std::string& book) {
    const auto& bytes = fake::files.at(book)->bytes;
    const auto& position = fake::files.at(bookCachePath(book) + "/progress.bin")->bytes;
    return std::string(bytes.begin(), bytes.end()) + "/" + std::string(position.begin(), position.end());
  };
  fake::failRenameFrom = "/f/a.epub";
  EXPECT_FALSE(renamestate::movePathWithState("/f/a.epub", "/g/a.epub", "TEST"));
  EXPECT_EQ(bookAndPosition("/f/a.epub"), "new/new");
  EXPECT_EQ(bookAndPosition("/g/a.epub"), "old/old");

  fake::failRenameFrom.clear();
  EXPECT_TRUE(renamestate::movePathWithState("/f/a.epub", "/g/a.epub", "TEST"));
  EXPECT_EQ(bookAndPosition("/g/a.epub"), "new/new");
  EXPECT_FALSE(Storage.exists("/f/a.epub"));
}

TEST_F(BookWalkTest, ARenameOfOnlyTheLetterCaseTakesTheStateAlong) {
  fake::ignoreCase = true;
  fake::add("/f/book.epub", "text");
  fake::add(bookCachePath("/f/book.epub") + "/progress.bin");
  fake::add(BookmarkUtil::getBookmarkPath("/f/book.epub"), "{}");
  ASSERT_TRUE(renamestate::renamePathWithState("/f/book.epub", "/f/Book.epub", "TEST"));
  EXPECT_EQ(fake::files.count("/f/Book.epub"), 1u);
  EXPECT_TRUE(Storage.exists((bookCachePath("/f/Book.epub") + "/progress.bin").c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/Book.epub").c_str()));
  EXPECT_FALSE(Storage.exists(bookCachePath("/f/book.epub").c_str()));

  // A folder, with the books inside.
  ASSERT_TRUE(renamestate::renamePathWithState("/f", "/F", "TEST"));
  EXPECT_EQ(fake::files.count("/F/Book.epub"), 1u);
  EXPECT_TRUE(Storage.exists((bookCachePath("/F/Book.epub") + "/progress.bin").c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/F/Book.epub").c_str()));
}

TEST_F(BookWalkTest, AnotherNameInUseIsTaken) {
  fake::ignoreCase = true;
  fake::add("/f/a.epub");
  fake::add("/f/b.epub");
  EXPECT_TRUE(renamestate::isTaken("/f/a.epub", "/f/B.epub"));
  EXPECT_FALSE(renamestate::isTaken("/f/a.epub", "/f/A.epub"));
  fake::add("/f/a.epub ");  // FAT finds a.epub under this name
  fake::openPathAliases["/f/a.epub "] = "/f/a.epub";
  EXPECT_TRUE(renamestate::isTaken("/f/a.epub", "/f/a.epub "));
  EXPECT_FALSE(renamestate::isTaken("/f/a.epub", "/f/c.epub"));
  EXPECT_FALSE(renamestate::renamePathWithState("/f/a.epub", "/f/B.epub", "TEST"));
  EXPECT_TRUE(Storage.exists("/f/a.epub"));
}

TEST_F(BookWalkTest, ARenameTakesTheStateOfMangaAndXtcBooksAlong) {
  fake::add("/f/Manga/panels.idx");
  fake::add("/f/c.xtc");
  for (const char* book : {"/f/Manga", "/f/c.xtc"}) {
    fake::add(bookCachePath(book) + "/progress.bin");
    fake::add(BookmarkUtil::getBookmarkPath(book), "{}");
  }
  ASSERT_TRUE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  for (const char* book : {"/g/Manga", "/g/c.xtc"}) {
    EXPECT_TRUE(Storage.exists((bookCachePath(book) + "/progress.bin").c_str())) << book;
    EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath(book).c_str())) << book;
  }
}

TEST_F(BookWalkTest, BookmarksSetAsideTwiceAreBothKept) {
  const std::string marks = BookmarkUtil::getBookmarkPath("/g/a.epub");
  for (const char* left : {"first", "second"}) {
    fake::files.erase("/g/a.epub");
    fake::add(marks, left);
    fake::add("/f/a.epub");
    fake::add(BookmarkUtil::getBookmarkPath("/f/a.epub"), "moved");
    ASSERT_TRUE(renamestate::renamePathWithState("/f/a.epub", "/g/a.epub", "TEST"));
    fake::files.erase(marks);
  }
  int kept = 0;
  for (const auto& [path, node] : fake::files) {
    if (path.starts_with(marks.substr(0, marks.size() - 5))) ++kept;
  }
  EXPECT_EQ(kept, 2);
}

TEST_F(BookWalkTest, ARollbackDoesNotBringBackAnOlderAside) {
  const std::string marks = BookmarkUtil::getBookmarkPath("/g/a.epub");
  fake::add("/f/a.epub");
  fake::add(BookmarkUtil::getBookmarkPath("/f/a.epub"), "{}");
  fake::add(marks + ".replaced", "older");
  fake::failRenameFrom = "/f/a.epub";
  EXPECT_FALSE(renamestate::renamePathWithState("/f/a.epub", "/g/a.epub", "TEST"));
  EXPECT_FALSE(Storage.exists(marks.c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/a.epub").c_str()));
}

TEST_F(BookWalkTest, ARollbackCutShortTakesNoStateOfOtherBooks) {
  for (const char* book : {"/f/s1/a.epub", "/f/s1/b.epub", "/f/s2/c.epub"}) fake::add(book);
  const std::string left = bookCachePath("/g/s2/c.epub") + "/other.bin";
  fake::add(left);
  fake::failRenameFrom = "/f";
  fake::onMoveBook = [] { fake::cutListingPath = "/f/s1"; };
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  fake::onMoveBook = nullptr;
  EXPECT_TRUE(Storage.exists(left.c_str()));
}

TEST_F(BookWalkTest, TheOtherFormOfAMangaBookKeepsTheSharedPosition) {
  fake::add("/f/Vol. 1/panels.idx");
  fake::add("/f/Vol. 1.matcha/panels.idx");
  const std::string position = bookCachePath("/f/Vol. 1") + "/progress.bin";
  fake::add(position);
  ASSERT_TRUE(renamestate::renamePathWithState("/f/Vol. 1", "/f/Band 1", "TEST"));
  EXPECT_TRUE(Storage.exists(position.c_str()));

  fake::add("/f/X/panels.idx");
  fake::add(bookCachePath("/f/X") + "/progress.bin");
  EXPECT_FALSE(renamestate::renamePathWithState("/f/X", "/f/Vol. 1", "TEST"));
  EXPECT_TRUE(Storage.exists(position.c_str()));
  EXPECT_TRUE(Storage.exists("/f/X"));
}

TEST_F(BookWalkTest, MangaVolumesTakeTheBookmarksTheyOnceShared) {
  // Older firmware had one file for both volumes, named up to the last dot.
  const std::string shared = BookmarkUtil::getOldMangaBookmarkPath("/f/Vol. 1");
  ASSERT_EQ(shared, BookmarkUtil::getOldMangaBookmarkPath("/f/Vol. 2"));
  for (const char* volume : {"/f/Vol. 1", "/f/Vol. 2", "/f/Other"}) fake::add(std::string(volume) + "/panels.idx");
  fake::add(shared, "shared");
  fake::add(BookmarkUtil::getBookmarkPath("/f/Other"), "other");
  // Vol. 2 still reads the old file.
  ASSERT_TRUE(renamestate::renamePathWithState("/f/Vol. 1", "/f/Band 1", "TEST"));
  EXPECT_TRUE(Storage.exists(shared.c_str()));
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/f/Band 1"))->bytes.size(), 6u);
  // Another volume has a file of its own.
  ASSERT_TRUE(renamestate::renamePathWithState("/f/Other", "/f/Vol. 3", "TEST"));
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/f/Vol. 3"))->bytes.size(), 5u);
  // All of them move with their folder, and come back with it if that fails.
  fake::failRenameFrom = "/f";
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/Vol. 2").c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/Vol. 3").c_str()));
  fake::failRenameFrom.clear();
  ASSERT_TRUE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/g/Vol. 2"))->bytes.size(), 6u);
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/g/Vol. 3"))->bytes.size(), 5u);
}

TEST_F(BookWalkTest, AVolumeKeepsTheOldBookmarksWhenTheirOwnerIsRenamed) {
  for (const char* owner : {"/f/Vol.epub", "/f/Vol"}) {
    SetUp();
    fake::add(owner == std::string("/f/Vol") ? "/f/Vol/panels.idx" : owner);
    fake::add("/f/Vol. 1/panels.idx");
    fake::add("/f/Vol. 1.jpg");  // no book
    fake::add(BookmarkUtil::getBookmarkPath(owner), "shared");
    ASSERT_TRUE(renamestate::renamePathWithState(owner, "/f/Ten.epub", "TEST")) << owner;
    EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/f/Vol. 1"))->bytes.size(), 6u) << owner;
    EXPECT_FALSE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/Vol. 1.jpg").c_str()));
  }
}

TEST_F(BookWalkTest, ABookRenamedToAnOldSharedNameDoesNotReplaceTheBookmarks) {
  for (const char* volume : {"/f/Vol. 1", "/f/Vol. 2", "/f/Foo"}) fake::add(std::string(volume) + "/panels.idx");
  fake::add(BookmarkUtil::getOldMangaBookmarkPath("/f/Vol. 1"), "shared");
  fake::add(BookmarkUtil::getBookmarkPath("/f/Foo"), "foo");
  ASSERT_TRUE(renamestate::renamePathWithState("/f/Foo", "/f/Vol", "TEST"));
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/f/Vol"))->bytes.size(), 3u);
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/f/Vol. 1"))->bytes.size(), 6u);
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/f/Vol. 2"))->bytes.size(), 6u);
}

TEST_F(BookWalkTest, ABookBesideAFolderWithADotLeavesItsVolumesTheirBookmarks) {
  fake::add("/Dr.epub");
  fake::add("/Dr. Stone/Vol 1/panels.idx");
  fake::add(BookmarkUtil::getBookmarkPath("/Dr.epub"), "shared");
  ASSERT_TRUE(renamestate::renamePathWithState("/Dr.epub", "/Doctor.epub", "TEST"));
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/Dr. Stone/Vol 1"))->bytes.size(), 6u);
}

TEST_F(BookWalkTest, AMangaFolderAndABookOfTheSameNameShareBookmarks) {
  fake::add("/f/Book/panels.idx");
  fake::add("/f/Book.epub");
  const std::string shared = BookmarkUtil::getBookmarkPath("/f/Book");
  ASSERT_EQ(shared, BookmarkUtil::getBookmarkPath("/f/Book.epub"));
  fake::add(shared, "shared");
  ASSERT_TRUE(renamestate::renamePathWithState("/f/Book", "/f/Manga", "TEST"));
  EXPECT_TRUE(Storage.exists(shared.c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/f/Manga").c_str()));
}

TEST_F(BookWalkTest, ARollbackIsNotMisledByAPictureWithTheNameOfABook) {
  fake::add("/f/Book.epub");
  fake::add("/f/Book.JPG");  // listed first
  const std::string marks = BookmarkUtil::getBookmarkPath("/f/Book.epub");
  fake::add(marks, "{}");
  fake::failRenameFrom = "/f";
  EXPECT_FALSE(renamestate::renamePathWithState("/f", "/g", "TEST"));
  EXPECT_TRUE(Storage.exists(marks.c_str()));
}

TEST_F(BookWalkTest, VolumesInAFolderWithADotEachKeepTheirBookmarks) {
  const char* const volumes[] = {"/Dr. Stone/Vol 1", "/Dr. Stone/Vol 2", "/Dr. Slump/Vol 1"};
  for (const char* volume : volumes) fake::add(std::string(volume) + "/panels.idx");
  const std::string shared = BookmarkUtil::getOldMangaBookmarkPath(volumes[0]);
  ASSERT_EQ(shared, BookmarkUtil::getOldMangaBookmarkPath(volumes[2]));
  fake::add(shared, "shared");
  fake::failRenameFrom = "/Dr. Stone";
  EXPECT_FALSE(renamestate::renamePathWithState("/Dr. Stone", "/Stone", "TEST"));
  EXPECT_FALSE(Storage.exists(BookmarkUtil::getBookmarkPath("/Stone/Vol 1").c_str()));
  fake::failRenameFrom.clear();
  ASSERT_TRUE(renamestate::renamePathWithState("/Dr. Stone", "/Stone", "TEST"));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/Stone/Vol 1").c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/Stone/Vol 2").c_str()));
  EXPECT_TRUE(Storage.exists(shared.c_str()));  // the volume in the other folder reads it
}

TEST_F(BookWalkTest, BookmarksOfVolumesStayApartInAFolderWithADot) {
  const auto contentOf = [](const std::string& path) {
    const auto& bytes = fake::files.at(BookmarkUtil::getBookmarkPath(path))->bytes;
    return std::string(bytes.begin(), bytes.end());
  };
  for (const char* volume : {"/Stone/Vol 1", "/Stone/Vol 2", "/Dr. Slump/Vol 1"}) {
    fake::add(std::string(volume) + "/panels.idx");
    fake::add(BookmarkUtil::getBookmarkPath(volume), volume);
  }
  ASSERT_TRUE(renamestate::renamePathWithState("/Stone", "/Dr. Stone", "TEST"));
  EXPECT_EQ(contentOf("/Dr. Stone/Vol 1"), "/Stone/Vol 1");
  EXPECT_EQ(contentOf("/Dr. Stone/Vol 2"), "/Stone/Vol 2");
  EXPECT_EQ(contentOf("/Dr. Slump/Vol 1"), "/Dr. Slump/Vol 1");
}

TEST_F(BookWalkTest, AnOldBookmarkNameCanBeTheNewOneOfAnotherBook) {
  // "/a/b_c.epub" had the file that "/a_b/c.epub" gets.
  const std::string first = BookmarkUtil::getBookmarkPath("/a/b_c.epub");
  ASSERT_EQ(first, BookmarkUtil::getBookmarkPath("/a_b/c.epub"));
  fake::add("/a/b_c.epub");
  fake::add("/a/c.epub");
  fake::add(first, "{}");
  fake::failRenameFrom = "/a";
  EXPECT_FALSE(renamestate::renamePathWithState("/a", "/a_b", "TEST"));
  EXPECT_TRUE(Storage.exists(first.c_str()));

  fake::failRenameFrom.clear();
  fake::add(BookmarkUtil::getBookmarkPath("/a/c.epub"), "{}");
  // Both have bookmarks: a rollback could not tell them apart, so nothing moves.
  EXPECT_FALSE(renamestate::renamePathWithState("/a", "/a_b", "TEST"));
  EXPECT_TRUE(Storage.exists(first.c_str()));
  EXPECT_TRUE(Storage.exists(BookmarkUtil::getBookmarkPath("/a/c.epub").c_str()));
}

TEST_F(BookWalkTest, AChainOfBookmarkNamesSurvivesARollback) {
  // Each book gets the bookmark name that the one before it had.
  const char* const books[] = {"/a/b_c.epub", "/a/c.epub"};
  ASSERT_EQ(BookmarkUtil::getBookmarkPath("/a_b/c.epub"), BookmarkUtil::getBookmarkPath(books[0]));
  for (const char* book : books) {
    fake::add(book);
    fake::add(BookmarkUtil::getBookmarkPath(book), book);
  }
  fake::failRenameFrom = "/a";
  EXPECT_FALSE(renamestate::renamePathWithState("/a", "/a_b", "TEST"));
  for (const char* book : books) {
    const auto marks = fake::files.find(BookmarkUtil::getBookmarkPath(book));
    ASSERT_NE(marks, fake::files.end()) << book;
    EXPECT_EQ(std::string(marks->second->bytes.begin(), marks->second->bytes.end()), book);
  }
}

TEST_F(BookWalkTest, ABookDoesNotTakeBookmarksThatJustGotItsOldName) {
  // Listed first, a.epub gets the file name that b_a.epub had.
  const std::string first = BookmarkUtil::getBookmarkPath("/a/a.epub");
  const std::string second = BookmarkUtil::getBookmarkPath("/a/b_a.epub");
  ASSERT_EQ(second, BookmarkUtil::getBookmarkPath("/a_b/a.epub"));
  fake::add("/a/a.epub");
  fake::add("/a/b_a.epub");
  fake::add(first, "first");
  fake::add(second, "second");
  EXPECT_FALSE(renamestate::renamePathWithState("/a", "/a_b", "TEST"));
  EXPECT_EQ(fake::files.at(first)->bytes.size(), 5u);
  EXPECT_EQ(fake::files.at(second)->bytes.size(), 6u);

  fake::files.erase(second);
  EXPECT_TRUE(renamestate::renamePathWithState("/a", "/a_b", "TEST"));
  EXPECT_EQ(fake::files.at(BookmarkUtil::getBookmarkPath("/a_b/a.epub"))->bytes.size(), 5u);
  EXPECT_FALSE(Storage.exists(BookmarkUtil::getBookmarkPath("/a_b/b_a.epub").c_str()));
}
