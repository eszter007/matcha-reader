#include <Arduino.h>
#include <Epub.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "ReaderPlaces.h"
#include "RenderLock.h"
#include "activities/ActivityResult.h"

namespace {
int renderLocks = 0;
}
RenderLock::RenderLock() { renderLocks++; }
RenderLock::~RenderLock() = default;

namespace {

const std::string CACHE = "/.crosspoint/epub_1";
const std::string LINKS = CACHE + "/links.bin";
const std::string JUMP = CACHE + "/jump.bin";
const std::string RECENT = CACHE + "/recent.bin";
constexpr int SPINE_COUNT = 400;

using Bytes = std::vector<uint8_t>;

Bytes fileBytes(const std::string& path) { return fake::files.count(path) ? fake::files[path]->bytes : Bytes{}; }
void writeFile(const std::string& path, const Bytes& bytes) {
  fake::add(path, std::string(bytes.begin(), bytes.end()));
}

void expectLink(const std::optional<ReaderPlaces::Link>& link, const int spineIndex, const int page) {
  ASSERT_TRUE(link.has_value());
  EXPECT_EQ(link->spineIndex, spineIndex);
  EXPECT_EQ(link->page, page);
}

class ReaderPlacesTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fakeMillis = 1000;
    halClock = {};
    SETTINGS = {};
    renderLocks = 0;
  }
  // A place read for longer than a pass-through, so the next one does not replace it.
  void read(const int spineIndex, const int page, const std::optional<uint32_t> offset = std::nullopt) {
    places.noteRecentPage(spineIndex, page, 20, 0, 0, offset);
    fakeMillis += RecentPages::PASS_THROUGH_MS;
  }
  static void setClock(const int year, const int month, const int day, const int hour, const int minute) {
    halClock.set = true;
    halClock.now = {};
    halClock.now.tm_year = year - 1900;
    halClock.now.tm_mon = month - 1;
    halClock.now.tm_mday = day;
    halClock.now.tm_hour = hour;
    halClock.now.tm_min = minute;
  }

  ReaderPlaces places;
};

TEST_F(ReaderPlacesTest, LinksReturnNewestFirstAndDropTheOldest) {
  EXPECT_FALSE(places.hasLink());
  EXPECT_FALSE(places.popLink().has_value());
  for (int i = 1; i <= 4; i++) places.pushLink({i, i * 10});
  expectLink(places.popLink(), 4, 40);
  expectLink(places.popLink(), 3, 30);
  expectLink(places.popLink(), 2, 20);
  EXPECT_FALSE(places.hasLink());
  places.pushLink({1, 2, 345});
  EXPECT_EQ(places.popLink()->text, std::optional<uint32_t>(345));
}

TEST_F(ReaderPlacesTest, NothingToKeepWritesNoFile) {
  places.save(CACHE);
  EXPECT_TRUE(fake::files.empty());
}

TEST_F(ReaderPlacesTest, LinkFileKeepsItsFormat) {
  places.pushLink({1, 2});
  places.pushLink({0x0102, 0x0304});
  places.save(CACHE);
  EXPECT_EQ(fileBytes(LINKS), (Bytes{2, 1, 0, 2, 0, 0x02, 0x01, 0x04, 0x03}));

  ReaderPlaces loaded;
  loaded.load(CACHE, SPINE_COUNT, false);
  EXPECT_FALSE(fake::files.count(LINKS));
  expectLink(loaded.popLink(), 0x0102, 0x0304);
  expectLink(loaded.popLink(), 1, 2);
  EXPECT_FALSE(loaded.hasLink());
}

TEST_F(ReaderPlacesTest, AFailedSaveKeepsTheOldFiles) {
  places.pushLink({1, 2});
  places.setJumpOrigin({3, 4, 5, 6, std::nullopt});
  read(1, 2);
  places.save(CACHE);
  const Bytes links = fileBytes(LINKS), jump = fileBytes(JUMP), recent = fileBytes(RECENT);
  ASSERT_FALSE(links.empty() || jump.empty() || recent.empty());

  places.pushLink({7, 8});
  places.setJumpOrigin({7, 8, 9, 10, std::nullopt});
  read(7, 8);
  for (const std::string& path : {LINKS, JUMP, RECENT}) {
    const Bytes before = fileBytes(path);
    for (std::string* fault : {&fake::failWritePath, &fake::failClosePath, &fake::failRenameFrom}) {
      *fault = path + ".tmp";
      places.save(CACHE);
      fault->clear();
      EXPECT_EQ(fileBytes(path), before) << path;
      EXPECT_FALSE(fake::files.count(path + ".tmp")) << path;
      EXPECT_FALSE(fake::files.count(path + ".bak")) << path;
    }
  }
  places.save(CACHE);
  EXPECT_NE(fileBytes(LINKS), links);
  EXPECT_NE(fileBytes(JUMP), jump);
  EXPECT_NE(fileBytes(RECENT), recent);
}

TEST_F(ReaderPlacesTest, UnusableLinkFilesAreDroppedWhole) {
  for (const Bytes& bytes : {Bytes{}, Bytes{0}, Bytes{1, 1, 0, 2},                   // empty, no links, cut short
                             Bytes{4, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1},  // too deep
                             Bytes{2, 1, 0, 2, 0, 9, 0, 2, 0}}) {                    // a chapter the book lacks
    writeFile(LINKS, bytes);
    ReaderPlaces loaded;
    loaded.load(CACHE, /*spineCount=*/9, false);
    EXPECT_FALSE(loaded.hasLink());
    EXPECT_FALSE(fake::files.count(LINKS));
  }
}

TEST_F(ReaderPlacesTest, JumpFileKeepsItsFormat) {
  places.setJumpOrigin({0x0102, 0x0304, 0x0506, 42, 0x0A0B0C0D});
  places.save(CACHE);
  EXPECT_EQ(fileBytes(JUMP), (Bytes{2, 0x02, 0x01, 0x04, 0x03, 0x06, 0x05, 42, 1, 0x0D, 0x0C, 0x0B, 0x0A}));

  ReaderPlaces loaded;
  loaded.load(CACHE, SPINE_COUNT, false);
  EXPECT_FALSE(fake::files.count(JUMP));
  ProgressChangeResult target;
  ASSERT_TRUE(loaded.jumpBackTarget(target));
  EXPECT_EQ(target.spineIndex, 0x0102);
  EXPECT_EQ(target.page, 0x0304);
  EXPECT_EQ(target.totalPages, 0x0506);
  EXPECT_TRUE(target.hasVisibleTextOffset);
  EXPECT_EQ(target.visibleTextOffset, 0x0A0B0C0Du);
  char label[8];
  loaded.formatJumpBackTarget(label, sizeof(label));
  EXPECT_STREQ(label, "42%");
}

TEST_F(ReaderPlacesTest, JumpOriginWithoutATextOffsetStaysWithoutOne) {
  places.setJumpOrigin({3, 4, 5, 6, std::nullopt});
  places.save(CACHE);
  EXPECT_EQ(fileBytes(JUMP), (Bytes{2, 3, 0, 4, 0, 5, 0, 6, 0, 0, 0, 0, 0}));
  ReaderPlaces loaded;
  loaded.load(CACHE, SPINE_COUNT, false);
  ProgressChangeResult target;
  ASSERT_TRUE(loaded.jumpBackTarget(target));
  EXPECT_FALSE(target.hasVisibleTextOffset);
}

// A version 1 file counted a vertical book's text offsets differently: there it opens by its page number.
TEST_F(ReaderPlacesTest, AnOlderJumpFileKeepsItsTextOffsetInAHorizontalBookOnly) {
  for (const bool vertical : {false, true}) {
    writeFile(JUMP, Bytes{1, 3, 0, 4, 0, 5, 0, 6, 1, 7, 0, 0, 0});
    ReaderPlaces loaded;
    loaded.load(CACHE, SPINE_COUNT, vertical);
    ProgressChangeResult target;
    ASSERT_TRUE(loaded.jumpBackTarget(target));
    EXPECT_EQ(target.page, 4);
    EXPECT_EQ(target.totalPages, 5);
    EXPECT_EQ(target.hasVisibleTextOffset, !vertical);
  }
  // This version's offsets count as both layouts count.
  writeFile(JUMP, Bytes{2, 3, 0, 4, 0, 5, 0, 6, 1, 7, 0, 0, 0});
  ReaderPlaces loaded;
  loaded.load(CACHE, SPINE_COUNT, true);
  ProgressChangeResult target;
  ASSERT_TRUE(loaded.jumpBackTarget(target));
  EXPECT_TRUE(target.hasVisibleTextOffset);
  EXPECT_EQ(target.visibleTextOffset, 7u);
}

TEST_F(ReaderPlacesTest, NoJumpOriginGivesNoTargetAndAnEmptyLabel) {
  ProgressChangeResult target;
  target.page = 7;
  EXPECT_FALSE(places.jumpBackTarget(target));
  EXPECT_EQ(target.page, 7);
  char label[8] = "old";
  places.formatJumpBackTarget(label, sizeof(label));
  EXPECT_STREQ(label, "");
}

TEST_F(ReaderPlacesTest, AJumpFileThatCouldNotBeReadIsKeptForTheNextOpen) {
  places.setJumpOrigin({3, 4, 5, 6, std::nullopt});
  places.save(CACHE);
  fake::failRead = 0;
  ReaderPlaces failed;
  failed.load(CACHE, SPINE_COUNT, false);
  EXPECT_FALSE(failed.hasJumpOrigin());
  EXPECT_TRUE(fake::files.count(JUMP));
  ReaderPlaces loaded;
  loaded.load(CACHE, SPINE_COUNT, false);
  EXPECT_TRUE(loaded.hasJumpOrigin());
}

TEST_F(ReaderPlacesTest, AJumpFileOfAnotherVersionOrBookIsDropped) {
  for (const Bytes& bytes :
       {Bytes{3, 3, 0, 4, 0, 5, 0, 6, 0, 0, 0, 0, 0}, Bytes{2, 9, 0, 4, 0, 5, 0, 6, 0, 0, 0, 0, 0}}) {
    writeFile(JUMP, bytes);
    ReaderPlaces loaded;
    loaded.load(CACHE, /*spineCount=*/9, false);
    EXPECT_FALSE(loaded.hasJumpOrigin());
    EXPECT_FALSE(fake::files.count(JUMP));
  }
}

TEST_F(ReaderPlacesTest, RecentPagesSkipThePageOnScreen) {
  read(1, 5, 1234);
  EXPECT_FALSE(places.hasRecentPages());
  read(3, 7);
  EXPECT_TRUE(places.hasRecentPages());
  read(6, 2);

  ProgressChangeResult target;
  EXPECT_FALSE(places.recentPageTarget(-1, target));
  EXPECT_FALSE(places.recentPageTarget(2, target));
  ASSERT_TRUE(places.recentPageTarget(0, target));
  EXPECT_EQ(target.spineIndex, 3);
  EXPECT_EQ(target.page, 7);
  EXPECT_FALSE(target.hasVisibleTextOffset);
  ASSERT_TRUE(places.recentPageTarget(1, target));
  EXPECT_EQ(target.spineIndex, 1);
  EXPECT_EQ(target.page, 5);
  EXPECT_EQ(target.totalPages, 20);
  EXPECT_TRUE(target.hasVisibleTextOffset);
  EXPECT_EQ(target.visibleTextOffset, 1234u);
}

TEST_F(ReaderPlacesTest, RecentPagesSurviveReopeningAndKeepTheirFile) {
  read(1, 5, 1234);
  read(3, 7);
  places.save(CACHE);
  ReaderPlaces loaded;
  loaded.load(CACHE, SPINE_COUNT, false);
  EXPECT_TRUE(fake::files.count(RECENT));
  ProgressChangeResult target;
  ASSERT_TRUE(loaded.recentPageTarget(0, target));
  EXPECT_EQ(target.spineIndex, 1);
  EXPECT_EQ(target.visibleTextOffset, 1234u);
  const Bytes before = fileBytes(RECENT);
  loaded.save(CACHE);
  EXPECT_EQ(fileBytes(RECENT), before);
}

TEST_F(ReaderPlacesTest, LabelsNameTheChapterThePageAndTheTime) {
  Epub epub;
  epub.chapters = {"One", "", "A chapter name longer than the row", "吾輩は猫である。名前はまだ無い。どこで生れたか",
                   "End"};
  setClock(2026, 2, 27, 9, 5);
  read(0, 1);
  setClock(2026, 2, 28, 0, 7);
  read(1, 8);
  setClock(2026, 3, 1, 12, 0);
  read(2, 0);
  halClock.set = false;
  read(3, 3);
  setClock(2026, 3, 1, 21, 14);
  read(4, 10);

  EXPECT_EQ(
      places.recentPageLabels(&epub),
      (std::vector<std::string>{"吾輩は猫である。名前はまだ無い。… · Page 4", "A chapter name l… · Page 1 · 12:00",
                                "Page 9 · Yesterday 00:07", "One · Page 2 · February 27, 09:05"}));
  EXPECT_EQ(renderLocks, 1);

  SETTINGS.clockFormat = 1;
  const auto labels = places.recentPageLabels(&epub);
  EXPECT_EQ(labels[1], "A chapter name l… · Page 1 · 12:00 PM");
  EXPECT_EQ(labels[2], "Page 9 · Yesterday 12:07 AM");
}

TEST_F(ReaderPlacesTest, NoLabelsTakesNoRenderLock) {
  Epub epub;
  read(0, 1);
  EXPECT_TRUE(places.recentPageLabels(&epub).empty());
  EXPECT_EQ(renderLocks, 0);
}

}  // namespace
