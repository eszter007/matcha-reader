#include <Arduino.h>
#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

#include "ReaderBookmarks.h"
#include "activities/RenderLock.h"
#include "util/BookmarkFile.h"

// In-memory BookmarkFile: the saved lists by book, and how many saves and loads to refuse.
namespace {
std::map<std::string, std::vector<BookmarkEntry>> savedLists;
int failSaves = 0;
int failLoads = 0;
int saveCount = 0;
bool unreadableFile = false;  // the book's file exists but cannot be read
bool listLocked = false;      // the render lock is held
int renderLocks = 0;
int cardWorkLocked = 0;  // file reads and writes made while it was
}  // namespace

RenderLock::RenderLock() {
  EXPECT_FALSE(listLocked);  // never nested
  listLocked = true;
  renderLocks++;
}
RenderLock::~RenderLock() { listLocked = false; }

BookmarkFile::Loaded BookmarkFile::loadChecked(const std::string& bookPath, std::vector<BookmarkEntry>& bookmarks,
                                               SyncState*) {
  if (listLocked) cardWorkLocked++;
  bookmarks.clear();
  if (failLoads > 0) {
    failLoads--;
    return Loaded::None;
  }
  const auto it = savedLists.find(bookPath);
  if (it == savedLists.end()) return Loaded::None;
  if (unreadableFile) return Loaded::Unreadable;
  bookmarks = it->second;
  return Loaded::Ok;
}

bool BookmarkFile::load(const std::string& bookPath, std::vector<BookmarkEntry>& bookmarks, SyncState* state) {
  return loadChecked(bookPath, bookmarks, state) == Loaded::Ok;
}

bool BookmarkFile::save(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks) {
  if (listLocked) cardWorkLocked++;
  saveCount++;
  if (unreadableFile && savedLists.count(bookPath) > 0) return false;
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
    unreadableFile = false;
    adds = 0;
    fakeMillis = 1000;
    listLocked = false;
    renderLocks = 0;
    cardWorkLocked = 0;
  }

  // The toggle as the readers do it.
  bool toggle(const Page& page) {
    const BookmarkMatch match{&page, &matchesPage};
    if (!bookmarks.readyToChange(BOOK, shown ? &match : nullptr)) return false;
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
  bool shown = false;  // the reader shows the page's mark, as the EPUB reader does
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

  // The next change reads the file again first.
  EXPECT_TRUE(toggle({6}));
  ASSERT_EQ(savedLists[BOOK].size(), 3u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 6);
  EXPECT_EQ(savedLists[BOOK][2].computedChapterProgress, 4);
}

// A load that found no file, as a card error can make it look, is tried again before a change.
TEST_F(ReaderBookmarksTest, NoFileAtOpenIsCheckedAgainBeforeAChange) {
  savedLists[BOOK] = {saved(3)};
  failLoads = 1;
  bookmarks.load(BOOK);
  EXPECT_TRUE(bookmarks.empty());
  EXPECT_TRUE(toggle({5}));
  ASSERT_EQ(savedLists[BOOK].size(), 2u);
  EXPECT_EQ(savedLists[BOOK][1].computedChapterProgress, 3);
}

// A file that cannot be read when the book opens is no empty list: nothing is saved over it, and the
// next change reads it again first.
TEST_F(ReaderBookmarksTest, AFileThatCannotBeReadIsNotSavedOver) {
  savedLists[BOOK] = {saved(3), saved(4)};
  unreadableFile = true;
  bookmarks.load(BOOK);
  EXPECT_TRUE(bookmarks.empty());

  EXPECT_FALSE(toggle({5}));
  EXPECT_EQ(saveCount, 0);
  EXPECT_EQ(adds, 0);
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_DICT_WRITE_FAILED);
  ASSERT_EQ(savedLists[BOOK].size(), 2u);

  unreadableFile = false;
  EXPECT_TRUE(toggle({5}));
  ASSERT_EQ(savedLists[BOOK].size(), 3u);
  EXPECT_EQ(savedLists[BOOK][0].computedChapterProgress, 5);
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_ADDED);
}

// A file that stops reading after the book opened is read again before the next change.
TEST_F(ReaderBookmarksTest, AFileThatStopsReadingIsReadAgainFirst) {
  savedLists[BOOK] = {saved(3)};
  bookmarks.load(BOOK);
  unreadableFile = true;
  EXPECT_FALSE(toggle({5}));
  EXPECT_EQ(bookmarks.entries().size(), 1u);

  unreadableFile = false;
  savedLists[BOOK].push_back(saved(7));  // what the file holds once it reads again
  EXPECT_TRUE(toggle({5}));
  ASSERT_EQ(savedLists[BOOK].size(), 3u);
  EXPECT_EQ(savedLists[BOOK][2].computedChapterProgress, 7);
}

// A toggle that read the file again leaves a mark the page did not show: the page shows it now.
TEST_F(ReaderBookmarksTest, AMarkFoundByTheReloadIsShownNotRemoved) {
  shown = true;
  savedLists[BOOK] = {saved(3), saved(5)};
  failLoads = 1;
  bookmarks.load(BOOK);
  EXPECT_FALSE(flagFor({5}));

  EXPECT_FALSE(toggle({5}));
  EXPECT_EQ(saveCount, 0);
  EXPECT_TRUE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_ADDED);
  EXPECT_EQ(savedLists[BOOK].size(), 2u);

  // The next toggle removes it.
  EXPECT_TRUE(toggle({5}));
  ASSERT_EQ(savedLists[BOOK].size(), 1u);
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_REMOVED);
}

// A shown mark that the file read again does not hold is gone: the toggle does not add it back.
TEST_F(ReaderBookmarksTest, AMarkTheReloadDoesNotFindIsNotAddedBack) {
  shown = true;
  savedLists[BOOK] = {saved(5)};
  bookmarks.load(BOOK);
  failSaves = 1;
  failLoads = 1;
  EXPECT_FALSE(toggle({6}));  // the save fails and the file does not read: the list is no longer the file's
  savedLists[BOOK].clear();   // a sync removed the bookmark meanwhile
  // The flag is still page 6's: the toggle works out page 5's mark itself.

  EXPECT_FALSE(toggle({5}));
  EXPECT_EQ(saveCount, 1);
  EXPECT_FALSE(bookmarks.pageBookmarked());
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_BOOKMARK_REMOVED);
}

// The paged readers show no mark: the toggle follows the file.
TEST_F(ReaderBookmarksTest, WithoutAShownMarkTheToggleFollowsTheFile) {
  savedLists[BOOK] = {saved(5)};
  failLoads = 1;
  bookmarks.load(BOOK);
  EXPECT_TRUE(toggle({5}));
  EXPECT_TRUE(savedLists[BOOK].empty());
}

// The list is changed only with the render lock held, and the card is never read or written with it held.
TEST_F(ReaderBookmarksTest, TheRenderLockCoversListChangesAndNoCardWork) {
  savedLists[BOOK] = {saved(3)};
  failLoads = 1;
  bookmarks.load(BOOK);  // no file found: the next change reads again
  const int afterLoad = renderLocks;
  EXPECT_GE(afterLoad, 1);
  shown = true;
  EXPECT_TRUE(toggle({5}));  // reload, add, save
  EXPECT_GT(renderLocks, afterLoad);
  failSaves = 1;
  EXPECT_FALSE(toggle({5}));  // remove, failed save, read back
  EXPECT_TRUE(toggle({3}));   // remove and save
  bookmarks.clear();
  EXPECT_FALSE(listLocked);
  EXPECT_EQ(cardWorkLocked, 0);
}

// A file that cannot be read for a moment keeps the list known before, for the menu and the page mark.
TEST_F(ReaderBookmarksTest, AnUnreadableReloadKeepsTheLastList) {
  savedLists[BOOK] = {saved(3), saved(4)};
  bookmarks.load(BOOK);
  unreadableFile = true;
  bookmarks.load(BOOK);
  EXPECT_EQ(bookmarks.entries().size(), 2u);
  EXPECT_TRUE(flagFor({4}));

  EXPECT_FALSE(toggle({4}));  // the toggle still waits for the file
  EXPECT_EQ(bookmarks.entries().size(), 2u);
  EXPECT_EQ(bookmarks.messageText(), StrId::STR_DICT_WRITE_FAILED);
}

// No bookmark file yet is an empty list that can be saved.
TEST_F(ReaderBookmarksTest, NoFileIsAnEmptyList) {
  bookmarks.load(BOOK);
  EXPECT_TRUE(toggle({2}));
  ASSERT_EQ(savedLists[BOOK].size(), 1u);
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
