#include <CardFiles.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "RecentBooksStore.h"
#include "network/ChunkedBody.h"
#include "network/WebDAVFiles.h"
#include "util/BookProgress.h"
#include "util/BookmarkUtil.h"

namespace {

std::string content(const std::string& path) {
  const auto found = fake::files.find(path);
  if (found == fake::files.end()) return "(none)";
  return {found->second->bytes.begin(), found->second->bytes.end()};
}

std::string progressPath(const std::string& book) { return bookCachePath(book) + "/progress.bin"; }

void addWithState(const std::string& book, const std::string& bytes) {
  fake::add(book, bytes);
  fake::add(progressPath(book), "progress of " + bytes);
  fake::add(BookmarkUtil::getBookmarkPath(book), "bookmarks of " + bytes);
}

void expectBookWithState(const std::string& book, const std::string& bytes) {
  EXPECT_EQ(content(book), bytes);
  EXPECT_EQ(content(progressPath(book)), "progress of " + bytes);
  // A case change leaves the bookmark file as it is: the card finds it under both names.
  EXPECT_EQ(content(fake::storedName(BookmarkUtil::getBookmarkPath(book))), "bookmarks of " + bytes);
}

// Bookmarks that gave way are kept: another book can share the file.
std::string keptBookmarks(const std::string& book) {
  return content(BookmarkUtil::getBookmarkPath(book) + ".replaced");
}

// Files on the card, folders left out.
size_t fileCount() {
  size_t count = 0;
  for (const auto& [path, node] : fake::files) count += node->directory ? 0 : 1;
  return count;
}

class WebDAVFilesTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::ignoreCase = true;
    fakeRecentBooks.moved.clear();
  }
};

}  // namespace

TEST_F(WebDAVFilesTest, AMoveThatChangesOnlyTheCaseKeepsTheBook) {
  addWithState("/c/book.epub", "one");
  EXPECT_EQ(davfiles::move("/c/book.epub", "/c/Book.epub", true).status, 204);
  expectBookWithState("/c/Book.epub", "one");
  EXPECT_EQ(fileCount(), 3u);
}

TEST_F(WebDAVFilesTest, ACaseChangeIsNotRefusedByOverwriteF) {
  fake::add("/c/book.epub", "one");
  EXPECT_EQ(davfiles::move("/c/book.epub", "/c/Book.epub", false).status, 204);
  EXPECT_EQ(content("/c/Book.epub"), "one");
}

TEST_F(WebDAVFilesTest, ACaseChangeOfAFolderKeepsItsBooks) {
  addWithState("/manga/one.epub", "one");
  addWithState("/manga/two.epub", "two");
  EXPECT_EQ(davfiles::move("/manga", "/Manga", true).status, 204);
  expectBookWithState("/Manga/one.epub", "one");
  expectBookWithState("/Manga/two.epub", "two");
  EXPECT_EQ(fileCount(), 6u);
}

// The cache, then the book to the name in between and to the new one.
TEST_F(WebDAVFilesTest, ACaseChangeThatFailsPutsTheBookBack) {
  for (int step = 0; step < 3; step++) {
    fake::reset();
    fake::ignoreCase = true;
    addWithState("/c/book.epub", "one");
    fake::failRename = step;
    ASSERT_EQ(davfiles::move("/c/book.epub", "/c/Book.epub", true).status, 500) << step;
    expectBookWithState("/c/book.epub", "one");
    EXPECT_EQ(fileCount(), 3u) << step;
  }
}

TEST_F(WebDAVFilesTest, ACaseChangeThatCannotBeUndoneKeepsTheBookUnderTheNameInBetween) {
  addWithState("/c/book.epub", "one");
  fake::failRenameFrom = "/c/book.moving.epub";
  EXPECT_EQ(davfiles::move("/c/book.epub", "/c/Book.epub", true).status, 500);
  EXPECT_EQ(content("/c/book.moving.epub"), "one");
  // Its state is under the wanted name, so a second try completes the rename.
  fake::failRenameFrom.clear();
  EXPECT_EQ(davfiles::move("/c/book.moving.epub", "/c/Book.epub", true).status, 201);
  expectBookWithState("/c/Book.epub", "one");
}

TEST_F(WebDAVFilesTest, ACopyThatChangesOnlyTheCaseIsRefused) {
  fake::add("/c/book.epub", "one");
  EXPECT_EQ(davfiles::copy("/c/book.epub", "/C/Book.epub", true).status, 403);
  EXPECT_EQ(content("/c/book.epub"), "one");
}

TEST_F(WebDAVFilesTest, ACopyOnItsOwnShortNameIsRefused) {
  fake::add("/c/long name.epub", "one");
  fake::openPathAliases["/c/LONGNA~1.EPU"] = "/c/long name.epub";
  fake::add("/c/LONGNA~1.EPU", "one");  // exists() finds it, open() leads to the long name
  EXPECT_EQ(davfiles::copy("/c/long name.epub", "/c/LONGNA~1.EPU", true).status, 403);
  EXPECT_EQ(content("/c/long name.epub"), "one");
}

TEST_F(WebDAVFilesTest, AFolderIsNotMovedIntoItself) {
  fake::add("/c/book.epub", "one");
  EXPECT_EQ(davfiles::move("/c", "/C/inner", true).status, 403);
  EXPECT_EQ(content("/c/book.epub"), "one");
}

TEST_F(WebDAVFilesTest, AFolderIsNotCopied) {
  fake::add("/c/book.epub", "one");
  EXPECT_EQ(davfiles::copy("/c", "/d", true).status, 403);
  EXPECT_FALSE(Storage.exists("/d"));
}

TEST_F(WebDAVFilesTest, ADestinationThatDoesNotOpenIsLeftAlone) {
  fake::add("/a/new.epub", "new");
  fake::add("/b/book.epub", "old");
  fake::failOpenPath = "/b/book.epub";
  EXPECT_EQ(davfiles::move("/a/new.epub", "/b/book.epub", true).status, 500);
  EXPECT_EQ(davfiles::copy("/a/new.epub", "/b/book.epub", true).status, 500);
  EXPECT_EQ(content("/a/new.epub"), "new");
  EXPECT_EQ(content("/b/book.epub"), "old");
}

TEST_F(WebDAVFilesTest, AFolderIsNotReplaced) {
  fake::add("/c/book.epub", "one");
  fake::add("/d/two.epub", "two");
  EXPECT_EQ(davfiles::move("/d/two.epub", "/c", true).status, 409);
  EXPECT_EQ(davfiles::copy("/d/two.epub", "/c", true).status, 409);
  EXPECT_EQ(content("/c/book.epub"), "one");
  EXPECT_EQ(content("/d/two.epub"), "two");
}

TEST_F(WebDAVFilesTest, AMoveTakesTheReadingStateAlong) {
  addWithState("/a/book.epub", "one");
  Storage.mkdir("/b");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 201);
  expectBookWithState("/b/book.epub", "one");
  EXPECT_EQ(fileCount(), 3u);
  EXPECT_EQ(fakeRecentBooks.moved, std::vector<std::string>{"/b/book.epub"});
}

TEST_F(WebDAVFilesTest, StateIsFoundWhenTheRequestSpellsTheNameInAnotherCase) {
  addWithState("/a/Book.epub", "one");
  EXPECT_EQ(davfiles::move("/A/BOOK.epub", "/A/new.epub", true).status, 201);
  expectBookWithState("/a/new.epub", "one");
}

TEST_F(WebDAVFilesTest, StateLeftByADeletedBookGivesWay) {
  addWithState("/a/book.epub", "one");
  addWithState("/b/book.epub", "old");
  fake::files.erase("/b/book.epub");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 201);
  expectBookWithState("/b/book.epub", "one");
  EXPECT_EQ(keptBookmarks("/b/book.epub"), "bookmarks of old");
  EXPECT_EQ(fileCount(), 4u);
}

TEST_F(WebDAVFilesTest, StateLeftByDeletedBooksGivesWayToAMovedFolder) {
  for (const char* name : {"one", "two"}) {
    addWithState(std::string("/a/") + name + ".epub", name);
    addWithState(std::string("/b/") + name + ".epub", "old");
  }
  Storage.removeDir("/b");
  EXPECT_EQ(davfiles::move("/a", "/b", true).status, 201);
  expectBookWithState("/b/one.epub", "one");
  expectBookWithState("/b/two.epub", "two");
}

TEST_F(WebDAVFilesTest, AMovedBookKeepsItsStateWhenTheReplacedBookHasNone) {
  addWithState("/a/book.epub", "new");
  fake::add("/b/book.epub", "old");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 204);
  expectBookWithState("/b/book.epub", "new");
  EXPECT_EQ(fileCount(), 3u);
}

TEST_F(WebDAVFilesTest, AMovedBookWithoutStateDoesNotOpenAtTheReplacedBooksPlace) {
  fake::add("/a/book.epub", "new");
  addWithState("/b/book.epub", "old");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 204);
  EXPECT_EQ(content("/b/book.epub"), "new");
  EXPECT_EQ(content(progressPath("/b/book.epub")), "(none)");
}

TEST_F(WebDAVFilesTest, BookmarksUnderTheNewNameStayWhenTheMovedFileHasNone) {
  // A client uploads to a temporary name and moves the file over the book.
  addWithState("/a/book.epub", "old");
  fake::add("/a/book.tmp", "new");
  EXPECT_EQ(davfiles::move("/a/book.tmp", "/a/book.epub", true).status, 204);
  EXPECT_EQ(content("/a/book.epub"), "new");
  EXPECT_EQ(content(BookmarkUtil::getBookmarkPath("/a/book.epub")), "bookmarks of old");
}

TEST_F(WebDAVFilesTest, AMoveReplacesAnExistingBook) {
  addWithState("/a/book.epub", "new");
  addWithState("/b/book.epub", "old");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 204);
  expectBookWithState("/b/book.epub", "new");
  EXPECT_EQ(keptBookmarks("/b/book.epub"), "bookmarks of old");
  EXPECT_EQ(fileCount(), 4u);
}

TEST_F(WebDAVFilesTest, AMoveWithOverwriteFKeepsBoth) {
  fake::add("/a/book.epub", "new");
  fake::add("/b/book.epub", "old");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", false).status, 412);
  EXPECT_EQ(davfiles::copy("/a/book.epub", "/b/book.epub", false).status, 412);
  EXPECT_EQ(content("/a/book.epub"), "new");
  EXPECT_EQ(content("/b/book.epub"), "old");
}

TEST_F(WebDAVFilesTest, AFailedMoveKeepsBothBooksAndTheirState) {
  addWithState("/a/book.epub", "new");
  addWithState("/b/book.epub", "old");
  fake::failRenameFrom = "/a/book.epub";
  EXPECT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 500);
  expectBookWithState("/a/book.epub", "new");
  expectBookWithState("/b/book.epub", "old");
  EXPECT_EQ(fileCount(), 6u);
}

// Whichever rename fails, both books are still on the card in full.
TEST_F(WebDAVFilesTest, AnyFailedRenameKeepsBothBooks) {
  for (int step = 0; step < 6; step++) {
    fake::reset();
    fake::ignoreCase = true;
    addWithState("/a/book.epub", "new");
    addWithState("/b/book.epub", "old");
    fake::failRename = step;
    ASSERT_EQ(davfiles::move("/a/book.epub", "/b/book.epub", true).status, 500) << step;
    expectBookWithState("/a/book.epub", "new");
    expectBookWithState("/b/book.epub", "old");
    EXPECT_EQ(fileCount(), 6u) << step;
  }
}

TEST_F(WebDAVFilesTest, AMissingSourceLeavesTheDestination) {
  fake::add("/b/book.epub", "old");
  EXPECT_EQ(davfiles::move("/b/none.epub", "/b/book.epub", true).status, 404);
  EXPECT_EQ(davfiles::copy("/b/none.epub", "/b/book.epub", true).status, 404);
  EXPECT_EQ(content("/b/book.epub"), "old");
}

TEST_F(WebDAVFilesTest, AMissingParentIsAConflict) {
  fake::add("/a/book.epub", "one");
  EXPECT_EQ(davfiles::move("/a/book.epub", "/none/book.epub", true).status, 409);
  EXPECT_EQ(davfiles::copy("/a/book.epub", "/none/book.epub", true).status, 409);
  EXPECT_EQ(content("/a/book.epub"), "one");
}

TEST_F(WebDAVFilesTest, ACopyIsCompleteAndLeavesNoTemporaryFile) {
  const std::string big(10000, 'x');
  fake::add("/a/book.epub", big);
  EXPECT_EQ(davfiles::copy("/a/book.epub", "/a/copy.epub", true).status, 201);
  EXPECT_EQ(content("/a/copy.epub"), big);
  EXPECT_EQ(content("/a/book.epub"), big);
  EXPECT_EQ(fileCount(), 2u);
}

TEST_F(WebDAVFilesTest, ABackupOfTheUserStays) {
  fake::add("/a/notes.txt", "now");
  fake::add("/a/notes.txt.bak", "backup");
  EXPECT_EQ(davfiles::copy("/a/notes.txt.bak", "/a/notes.txt", true).status, 204);
  EXPECT_EQ(content("/a/notes.txt"), "backup");
  EXPECT_EQ(content("/a/notes.txt.bak"), "backup");
  EXPECT_EQ(fileCount(), 2u);
}

TEST_F(WebDAVFilesTest, AFailedCopyKeepsTheOldFile) {
  const auto expectOldKept = [](const char* what) {
    EXPECT_EQ(davfiles::copy("/a/book.epub", "/b/book.epub", true).status, 500) << what;
    EXPECT_EQ(content("/b/book.epub"), "old") << what;
    EXPECT_EQ(content("/a/book.epub"), std::string(10000, 'x')) << what;
    EXPECT_EQ(fileCount(), 2u) << what;
  };
  fake::add("/a/book.epub", std::string(10000, 'x'));
  fake::add("/b/book.epub", "old");
  fake::failWrite = 1;
  expectOldKept("write");
  fake::failRead = 1;
  expectOldKept("read");
  fake::failClosePath = "/b/book.epub.davtmp";
  expectOldKept("close");
  fake::failAlloc = 0;
  expectOldKept("memory");
  for (int step = 0; step < 2; step++) {
    fake::failRename = step;
    expectOldKept("rename");
  }
}

TEST_F(WebDAVFilesTest, AFailedCopyOfAFontKeepsTheOldFont) {
  fake::add("/a/new.ttf", "new");
  fake::add("/fonts/Serif.ttf", "old");
  fake::failRename = 1;
  EXPECT_EQ(davfiles::copy("/a/new.ttf", "/fonts/Serif.ttf", true).status, 500);
  EXPECT_EQ(content("/fonts/Serif.ttf"), "old");
  EXPECT_EQ(davfiles::copy("/a/new.ttf", "/fonts/Serif.ttf", true).status, 204);
  EXPECT_EQ(content("/fonts/Serif.ttf"), "new");
  EXPECT_EQ(fileCount(), 2u);
}

TEST_F(WebDAVFilesTest, AFailedCopyOfANewFontLeavesTheUsersBackupAlone) {
  fake::add("/a/new.ttf", "new");
  fake::add("/fonts/Serif.ttf.bak", "mine");
  fake::failClosePath = "/fonts/Serif.ttf.part";
  EXPECT_EQ(davfiles::copy("/a/new.ttf", "/fonts/Serif.ttf", true).status, 500);
  fake::failRenameFrom = "/fonts/Serif.ttf.part";
  EXPECT_EQ(davfiles::copy("/a/new.ttf", "/fonts/Serif.ttf", true).status, 500);
  EXPECT_EQ(content("/fonts/Serif.ttf.bak"), "mine");
  EXPECT_EQ(fileCount(), 2u);
}

TEST_F(WebDAVFilesTest, AFailedReplaceKeepsTheOnlyCopyLeft) {
  fake::add("/a/book.epub.davtmp", "new");
  davfiles::discardTemp("/a/book.epub", true);  // the old file is gone
  EXPECT_EQ(content("/a/book.epub.davtmp"), "new");
  davfiles::discardTemp("/a/book.epub", false);  // there never was one
  EXPECT_EQ(content("/a/book.epub.davtmp"), "(none)");
}

namespace {

// Decodes `wire` in pieces of `step` bytes, as the network may deliver it.
std::string decodeBody(const std::string& wire, const size_t step, ChunkedBody& body) {
  std::string out;
  for (size_t pos = 0; pos < wire.size(); pos += step) {
    std::string piece = wire.substr(pos, step);
    const size_t count = body.decode(reinterpret_cast<uint8_t*>(piece.data()), piece.size());
    out += piece.substr(0, count);
  }
  return out;
}

}  // namespace

TEST(ChunkedBodyTest, DecodesTheSameInPiecesOfAnySize) {
  const std::string wire =
      "5\r\nhello\r\n1A;name=\"x\"\r\n\r\n0\r\n\r\nabcdefghijklmnopqrs\r\n0\r\nTrailer: 1\r\n\r\nrest";
  for (size_t step = 1; step <= wire.size(); step++) {
    ChunkedBody body;
    EXPECT_EQ(decodeBody(wire, step, body), "hello\r\n0\r\n\r\nabcdefghijklmnopqrs") << step;
    EXPECT_TRUE(body.done()) << step;
  }
}

TEST(ChunkedBodyTest, AnEmptyBodyIsDone) {
  ChunkedBody body;
  EXPECT_EQ(decodeBody("0\r\n\r\n", 3, body), "");
  EXPECT_TRUE(body.done());
}

TEST(ChunkedBodyTest, ABodyThatEndsEarlyIsNotDone) {
  for (const char* wire : {"", "5", "5\r\nhel", "5\r\nhello", "5\r\nhello\r\n", "5\r\nhello\r\n0\r\n"}) {
    ChunkedBody body;
    decodeBody(wire, 2, body);
    EXPECT_FALSE(body.done()) << wire;
    EXPECT_FALSE(body.failed()) << wire;
  }
}

TEST(ChunkedBodyTest, WrongFramingFails) {
  for (const char* wire : {"hello", "\r\n", "-5\r\nhello", "3\r\nhello\r\n", "123456789\r\n"}) {
    ChunkedBody body;
    decodeBody(wire, 2, body);
    EXPECT_TRUE(body.failed()) << wire;
    EXPECT_FALSE(body.done()) << wire;
  }
}

TEST(ChunkedBodyTest, ABodyThatCannotBeReadIsRefused) {
  EXPECT_EQ(bodyRefusal("", "12"), 0);
  EXPECT_EQ(bodyRefusal("", "0"), 0);
  EXPECT_EQ(bodyRefusal("Chunked", ""), 0);
  EXPECT_EQ(bodyRefusal("", ""), 411);
  EXPECT_EQ(bodyRefusal("chunked", "12"), 400);
  EXPECT_EQ(bodyRefusal("gzip, chunked", ""), 501);
}

TEST_F(WebDAVFilesTest, AnUploadThatReplacesAFileKeepsTheUsersBackup) {
  fake::add("/a/book.epub", "old");
  fake::add("/a/book.epub.bak", "mine");
  fake::add("/a/book.epub.part", "new");
  EXPECT_TRUE(cardfiles::replaceFile("/a/book.epub.part", "/a/book.epub"));
  EXPECT_EQ(content("/a/book.epub"), "new");
  EXPECT_EQ(content("/a/book.epub.bak"), "mine");
  EXPECT_EQ(fileCount(), 2u);
}
