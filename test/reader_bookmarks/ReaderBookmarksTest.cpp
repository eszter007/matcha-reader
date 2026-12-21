#include <Arduino.h>
#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

#include "ReaderBookmarks.h"
#include "util/BookmarkFile.h"

// In-memory BookmarkFile: the saved lists by book, and how many saves and loads to refuse.
namespace {
std::map<std::string, std::vector<BookmarkEntry>> savedLists;
int failSaves = 0;
int failLoads = 0;
int saveCount = 0;
}  // namespace

bool BookmarkFile::load(const std::string& bookPath, std::vector<BookmarkEntry>& bookmarks, SyncState*) {
  bookmarks.clear();
  if (failLoads > 0) {
    failLoads--;
    return false;
  }
  const auto it = savedLists.find(bookPath);
  if (it == savedLists.end()) return false;
  bookmarks = it->second;
  return true;
}

bool BookmarkFile::save(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks) {
  saveCount++;
  if (failSaves > 0) {
    failSaves--;
    return false;
  }
  savedLists[bookPath] = bookmarks;
  return true;
}

namespace {

const std::string BOOK = "/books/a.epub";

// A page as the paged readers match it: one page number.
struct Page {
  uint16_t number;
};

bool matchesPage(const void* ctx, const BookmarkEntry& b) {
  return b.computedChapterProgress == static_cast<const Page*>(ctx)->number;
}

BookmarkEntry saved(const uint16_t page) {
  BookmarkEntry entry;
  entry.computedChapterProgress = page;
  return entry;
}

class ReaderBookmarksTest : public testing::Test {
 protected:
  void SetUp() override {
    savedLists.clear();
    failSaves = 0;
    failLoads = 0;
    saveCount = 0;
    adds = 0;
    fakeMillis = 1000;
  }

  // The toggle as the readers do it.
  bool toggle(const Page& page) {
    if (!bookmarks.removeMatching({&page, &matchesPage})) {
      BookmarkEntry entry;
      entry.computedChapterProgress = page.number;
      entry.summary = "page " + std::to_string(page.number);
      adds++;
      bookmarks.add(entry);
    }
    return bookmarks.save(BOOK, {&page, &matchesPage});
  }
  bool flagFor(Page page) {
    bookmarks.updatePageFlag({&page, &matchesPage});
    return bookmarks.pageBookmarked();
  }

  ReaderBookmarks bookmarks;
  int adds = 0;
};

TEST_F(ReaderBookmarksTest, LoadReplacesTheListAndLeavesTheFlagToTheRule) {
  savedLists[BOOK] = {saved(3), saved(7)};
  bookmarks.load(BOOK);
  EXPECT_FALSE(bookmarks.empty());
  EXPECT_FALSE(bookmarks.pageBookmarked());
  EXPECT_TRUE(flagFor({7}));
  EXPECT_FALSE(flagFor({4}));

  bookmarks.load("/books/other.epub");
  EXPECT_TRUE(bookmarks.empty());
}

TEST_F(ReaderBookmarksTest, ToggleAddsFirstInListThenRemoves) {
  savedLists[BOOK] = {saved(3)};
  bookmarks.load(BOOK);

  Page page{5};
  EXPECT_TRUE(toggle(page));
  EXPECT_EQ(adds, 1);
  EXPECT_TRUE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_ADDED);
  ASSERT_EQ(savedLists[BOOK].size(), 2u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 5);
  EXPECT_EQ(savedLists[BOOK][0].summary, "page 5");
  EXPECT_EQ(savedLists[BOOK][1].computedChapterProgress, 3);

  EXPECT_TRUE(toggle(page));
  EXPECT_EQ(adds, 1);  // nothing is added after a removal
  EXPECT_FALSE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_REMOVED);
  ASSERT_EQ(savedLists[BOOK].size(), 1u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 3);

  EXPECT_TRUE(toggle(page));
  EXPECT_TRUE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_ADDED);
}

TEST_F(ReaderBookmarksTest, ToggleRemovesEveryMatchOfThePage) {
  savedLists[BOOK] = {saved(5), saved(3), saved(5)};
  bookmarks.load(BOOK);
  Page page{5};
  EXPECT_TRUE(toggle(page));
  EXPECT_EQ(adds, 0);
  ASSERT_EQ(savedLists[BOOK].size(), 1u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 3);
}

TEST_F(ReaderBookmarksTest, AFailedSaveLeavesWhatTheFileHolds) {
  Page page{2};
  failSaves = 1;
  EXPECT_FALSE(toggle(page));
  EXPECT_EQ(saveCount, 1);
  EXPECT_TRUE(savedLists.find(BOOK) == savedLists.end());
  EXPECT_FALSE(bookmarks.pageBookmarked());
  EXPECT_TRUE(bookmarks.empty());
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_DICT_WRITE_FAILED);

  // A failed removal keeps the saved bookmark, and the next toggle removes it.
  savedLists[BOOK] = {saved(2), saved(4)};
  bookmarks.load(BOOK);
  EXPECT_NE(bookmarks.messageText(), StrId::STR_DICT_WRITE_FAILED);
  failSaves = 1;
  EXPECT_FALSE(toggle(page));
  EXPECT_TRUE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.entries().size(), 2u);
  EXPECT_TRUE(toggle(page));
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_REMOVED);
  ASSERT_EQ(savedLists[BOOK].size(), 1u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 4);
  EXPECT_FALSE(bookmarks.pageBookmarked());
}

// A file that cannot be read after a failed save is no empty list: the next save must not lose its bookmarks.
TEST_F(ReaderBookmarksTest, AnUnreadableFileAfterAFailedSaveKeepsTheList) {
  savedLists[BOOK] = {saved(3), saved(4)};
  bookmarks.load(BOOK);
  failSaves = 1;
  failLoads = 1;
  EXPECT_FALSE(toggle({5}));
  EXPECT_FALSE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.entries().size(), 2u);

  failSaves = 1;
  failLoads = 1;
  EXPECT_FALSE(toggle({4}));
  EXPECT_FALSE(bookmarks.pageBookmarked());
  EXPECT_TRUE(toggle({6}));
  ASSERT_EQ(savedLists[BOOK].size(), 2u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 6);
  EXPECT_EQ(savedLists[BOOK][1].computedChapterProgress, 3);
}

TEST_F(ReaderBookmarksTest, ClearDropsListAndFlag) {
  savedLists[BOOK] = {saved(1)};
  bookmarks.load(BOOK);
  EXPECT_TRUE(flagFor({1}));
  bookmarks.clear();
  EXPECT_TRUE(bookmarks.empty());
  EXPECT_FALSE(bookmarks.pageBookmarked());
}

TEST_F(ReaderBookmarksTest, MessageExpiresOnceAfterItsDuration) {
  EXPECT_FALSE(bookmarks.expireMessage(2500));
  bookmarks.showMessage();
  EXPECT_TRUE(bookmarks.messageVisible());
  fakeMillis += 2499;
  EXPECT_FALSE(bookmarks.expireMessage(2500));
  fakeMillis += 1;
  EXPECT_TRUE(bookmarks.expireMessage(2500));
  EXPECT_FALSE(bookmarks.messageVisible());
  EXPECT_FALSE(bookmarks.expireMessage(2500));
}

}  // namespace
