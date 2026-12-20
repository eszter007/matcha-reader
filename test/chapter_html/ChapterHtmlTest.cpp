#include <gtest/gtest.h>

#include <string>
#include <utility>

#include "ChapterHtml.h"

namespace {
const std::string CACHE = "/.crosspoint/epub_1";
const std::string CACHED = CACHE + "/html/4.html";
const std::string TEMP = CACHE + "/html/.tmp_4.html";

// The chapter in the book: the first `failures` attempts write half of it and fail.
struct Book {
  std::string text = "<html>chapter</html>";
  int failures = 0;
  mutable int calls = 0;
};

bool unpack(const void* ctx, HalFile& out) {
  const auto& book = *static_cast<const Book*>(ctx);
  const bool fails = book.calls++ < book.failures;
  const size_t size = fails ? book.text.size() / 2 : book.text.size();
  return out.write(book.text.data(), size) == size && !fails;
}

bool open(ChapterHtml& html, const Book& book) { return html.open("TST", CACHE, 4, &unpack, &book); }

std::string bytes(const std::string& path) {
  const auto& data = fake::nodes.at(path)->bytes;
  return std::string(data.begin(), data.end());
}

class ChapterHtmlTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::addDir(CACHE);
  }
  Book book;
};
}  // namespace

TEST_F(ChapterHtmlTest, UnpacksOnceAndReusesTheFile) {
  {
    ChapterHtml first;
    ASSERT_TRUE(open(first, book));
    EXPECT_EQ(first.path(), CACHED);
  }
  EXPECT_EQ(bytes(CACHED), book.text);  // the build is gone, the file stays
  EXPECT_FALSE(fake::has(TEMP));

  ChapterHtml second;
  ASSERT_TRUE(open(second, book));
  EXPECT_EQ(second.path(), CACHED);
  EXPECT_EQ(book.calls, 1);
}

TEST_F(ChapterHtmlTest, RemovesTheTempFileOfOlderVerticalBuilds) {
  const std::string oldTemp = CACHE + "/.tmp_v4.html";
  const std::string otherChapter = CACHE + "/.tmp_v5.html";
  fake::addFile(oldTemp, "half a chapter");
  fake::addFile(otherChapter, "half a chapter");
  fake::addDir(CACHE + "/html");
  fake::addFile(CACHED, book.text);

  ChapterHtml html;
  ASSERT_TRUE(open(html, book));
  EXPECT_FALSE(fake::has(oldTemp));
  EXPECT_TRUE(fake::has(otherChapter));  // removed when its chapter is opened
  EXPECT_EQ(book.calls, 0);
}

TEST_F(ChapterHtmlTest, RetriesAFailedUnpackFromAnEmptyFile) {
  book.failures = 2;
  ChapterHtml html;
  ASSERT_TRUE(open(html, book));
  EXPECT_EQ(book.calls, 3);
  EXPECT_EQ(bytes(CACHED), book.text);
}

TEST_F(ChapterHtmlTest, GivesUpAfterThreeAttemptsAndLeavesNothing) {
  book.failures = 3;
  {
    ChapterHtml html;
    EXPECT_FALSE(open(html, book));
    EXPECT_FALSE(fake::has(TEMP));
  }
  EXPECT_EQ(book.calls, 3);
  EXPECT_FALSE(fake::has(CACHED));
  // Nothing remembers the failure: the next build unpacks the chapter.
  ChapterHtml next;
  EXPECT_TRUE(open(next, book));
}

TEST_F(ChapterHtmlTest, AFailedCloseIsNotACompleteFile) {
  fake::failCloses = 3;
  ChapterHtml html;
  EXPECT_FALSE(open(html, book));
  EXPECT_FALSE(fake::has(CACHED));
  EXPECT_FALSE(fake::has(TEMP));
}

TEST_F(ChapterHtmlTest, RetriesWhenTheTempFileDoesNotOpen) {
  fake::failOpens = 2;
  ChapterHtml html;
  ASSERT_TRUE(open(html, book));
  EXPECT_EQ(book.calls, 1);
  EXPECT_EQ(html.path(), CACHED);
}

TEST_F(ChapterHtmlTest, ATempFileLeftByAPowerLossIsNotUsed) {
  fake::addDir(CACHE + "/html");
  fake::addFile(TEMP, "<html>cut sh");
  ChapterHtml html;
  ASSERT_TRUE(open(html, book));
  EXPECT_EQ(book.calls, 1);
  EXPECT_EQ(bytes(CACHED), book.text);
  EXPECT_FALSE(fake::has(TEMP));
}

TEST_F(ChapterHtmlTest, AFailedRenameServesTheTempFileForThisBuildOnly) {
  fake::failRename = true;
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    EXPECT_EQ(html.path(), TEMP);
    EXPECT_EQ(bytes(TEMP), book.text);
  }
  EXPECT_FALSE(fake::has(TEMP));
  EXPECT_FALSE(fake::has(CACHED));
}

TEST_F(ChapterHtmlTest, PromoteTriesAFailedRenameAgain) {
  fake::failRename = true;
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    fake::failRename = false;
    html.promote();
    EXPECT_EQ(html.path(), CACHED);
  }
  EXPECT_EQ(bytes(CACHED), book.text);
  EXPECT_FALSE(fake::has(TEMP));
}

TEST_F(ChapterHtmlTest, AnEmptyFileLeftByAFailedRenameIsRemoved) {
  fake::failRename = true;
  fake::renameLeaves = fake::RenameLeaves::EmptyFile;
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    EXPECT_EQ(html.path(), TEMP);
    EXPECT_EQ(bytes(TEMP), book.text);
  }
  EXPECT_FALSE(fake::has(CACHED));
}

TEST_F(ChapterHtmlTest, ARenameThatFailedAfterTheDataMovedKeepsBothNames) {
  fake::failRename = true;
  fake::renameLeaves = fake::RenameLeaves::SharedData;
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    EXPECT_EQ(html.path(), CACHED);
  }
  EXPECT_EQ(bytes(CACHED), book.text);
  EXPECT_TRUE(fake::has(TEMP));  // removing it would free the data of both
}

TEST_F(ChapterHtmlTest, ARenameThatFailedAfterTheOldNameWentUsesTheNewName) {
  fake::failRename = true;
  fake::renameLeaves = fake::RenameLeaves::OnlyNewName;
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    EXPECT_EQ(html.path(), CACHED);
  }
  EXPECT_EQ(bytes(CACHED), book.text);
}

TEST_F(ChapterHtmlTest, BothNamesStayWhenTheNewOneCannotBeRead) {
  fake::failRename = true;
  fake::failReadOpens = true;
  fake::renameLeaves = fake::RenameLeaves::SharedData;
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    EXPECT_EQ(html.path(), TEMP);
  }
  EXPECT_TRUE(fake::has(CACHED));
  EXPECT_TRUE(fake::has(TEMP));
}

TEST_F(ChapterHtmlTest, AnEmptyCachedFileIsUnpackedAgain) {
  fake::addDir(CACHE + "/html");
  fake::addFile(CACHED, "");  // power loss during the rename
  ChapterHtml html;
  ASSERT_TRUE(open(html, book));
  EXPECT_EQ(book.calls, 1);
  EXPECT_EQ(bytes(CACHED), book.text);
}

TEST_F(ChapterHtmlTest, DiscardRemovesADamagedFileSoTheNextBuildUnpacks) {
  fake::addDir(CACHE + "/html");
  fake::addFile(CACHED, "<html>damag");
  {
    ChapterHtml html;
    ASSERT_TRUE(open(html, book));
    EXPECT_EQ(book.calls, 0);
    html.discard();
    EXPECT_TRUE(fake::has(CACHED));  // not while the parser may hold it open
  }
  EXPECT_FALSE(fake::has(CACHED));
  ChapterHtml next;
  ASSERT_TRUE(open(next, book));
  EXPECT_EQ(bytes(CACHED), book.text);
}

namespace {
enum class Read { Fails, ReachesEnd, Stops };

// One build of a chapter. Returns how often the book was unpacked for it.
int build(const Book& book, const Read read, const int spine = 4) {
  const int before = book.calls;
  ChapterHtml html;
  EXPECT_TRUE(html.open("TST", CACHE, spine, &unpack, &book));
  if (read == Read::Fails) html.readFailed();
  if (read == Read::ReachesEnd) html.readToEnd();
  return book.calls - before;
}
}  // namespace

TEST_F(ChapterHtmlTest, ASecondReadErrorInARowUnpacksTheChapterAgain) {
  EXPECT_EQ(build(book, Read::ReachesEnd), 1);
  EXPECT_EQ(build(book, Read::Fails), 0);
  EXPECT_TRUE(fake::has(CACHED));
  EXPECT_EQ(build(book, Read::Stops), 0);  // low memory in between proves nothing about the file
  EXPECT_EQ(build(book, Read::Fails), 0);
  EXPECT_FALSE(fake::has(CACHED));
  // The count starts again with the new file.
  EXPECT_EQ(build(book, Read::Fails), 1);
  EXPECT_TRUE(fake::has(CACHED));
  EXPECT_EQ(build(book, Read::ReachesEnd), 0);
}

TEST_F(ChapterHtmlTest, ReadErrorsApartKeepTheFile) {
  build(book, Read::ReachesEnd);
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(build(book, Read::Fails), 0);
    EXPECT_EQ(build(book, Read::ReachesEnd), 0);
  }
  EXPECT_TRUE(fake::has(CACHED));
}

TEST_F(ChapterHtmlTest, AReadErrorInAnotherChapterDoesNotCount) {
  build(book, Read::Fails, 4);
  build(book, Read::Fails, 5);
  EXPECT_TRUE(fake::has(CACHED));
  EXPECT_TRUE(fake::has(CACHE + "/html/5.html"));
  build(book, Read::ReachesEnd, 4);  // does not clear chapter 5
  build(book, Read::Fails, 5);
  EXPECT_FALSE(fake::has(CACHE + "/html/5.html"));
}

TEST_F(ChapterHtmlTest, MovingHandsOverTheCleanup) {
  fake::failRename = true;
  ChapterHtml owner;
  {
    ChapterHtml local;
    ASSERT_TRUE(open(local, book));
    owner = std::move(local);
  }
  EXPECT_EQ(owner.path(), TEMP);
  EXPECT_TRUE(fake::has(TEMP));
}
