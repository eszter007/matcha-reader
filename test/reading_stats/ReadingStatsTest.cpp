// Covers what neither the emulator nor the device can show without months of real history:
// streak boundaries, session counting, per-language independence, and the save/load round trip.
#include <HalStorage.h>  // the stub: provides testRoot()
#include <I18n.h>
#include <SdSystemDir.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "BookActivity.h"
#include "BookStats.h"
#include "BookStatsDownload.h"
#include "ReadingStatsStore.h"
#include "test/ScopedTempDir.h"
#include "util/DateFormat.h"

namespace {

// The stores write through the HalStorage stub. Each test gets its own root: ctest runs them
// as parallel processes, so a fixed root races.
class StatsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    testRoot() = tempDir_.path().string();
    HalFileTest::reset();
    ASSERT_TRUE(std::filesystem::create_directories(testRoot() + "/system"));
    READING_STATS_STORE = ReadingStatsStore{};
  }
  ScopedTempDir tempDir_;
};

// 2026-08-08 is the anchor for every fixture below.
constexpr uint16_t Y = 2026;
constexpr uint8_t M = 8;

// What a reader does for an open in which a page was turned or a minute passed.
bool readSession(const char* path) { return BookStats::recordOpen(path) && BookStats::recordSession(path); }

}  // namespace

TEST_F(StatsTest, StreakCountsConsecutiveDaysEndingToday) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 5; d <= 8; d++) s.addMinutes(Y, M, d, 10);
  EXPECT_EQ(s.getStreak(Y, M, 8), 4);
  EXPECT_EQ(s.getLongestStreak(), 4);
  EXPECT_EQ(s.getDaysRead(), 4);
  EXPECT_EQ(s.getTotalMinutes(), 40u);
}

TEST_F(StatsTest, GapBreaksCurrentStreakButNotLongest) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 1; d <= 6; d++) s.addMinutes(Y, M, d, 10);
  s.addMinutes(Y, M, 8, 10);  // nothing on the 7th
  EXPECT_EQ(s.getStreak(Y, M, 8), 1);
  EXPECT_EQ(s.getLongestStreak(), 6);
}

// Until today is read the streak runs to yesterday; a whole missed day ends it.
TEST_F(StatsTest, NotReadTodayKeepsYesterdaysStreak) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 1; d <= 7; d++) s.addMinutes(Y, M, d, 10);
  EXPECT_EQ(s.getStreak(Y, M, 8), 7);
  EXPECT_EQ(s.getStreak(Y, M, 9), 0);
  EXPECT_EQ(s.getLongestStreak(), 7);

  for (uint8_t d = 5; d <= 7; d++) s.addLanguageMinutes("ja", 10, Y, M, d);
  EXPECT_EQ(s.getStreak("ja", Y, M, 8), 3);
  EXPECT_EQ(s.getStreak("ja", Y, M, 9), 0);

  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  EXPECT_EQ(s.summarize(Y, M, 8, nullptr).streak, 7);
  EXPECT_EQ(s.summarize(Y, M, 9, nullptr).streak, 0);
}

// A day after today (a forward clock jump) neither counts nor stands in for today.
TEST_F(StatsTest, NotReadTodayIgnoresFutureDays) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 6, 10);
  s.addMinutes(Y, M, 7, 10);
  s.addMinutes(Y, M, 10, 10);
  EXPECT_EQ(s.getStreak(Y, M, 8), 2);
}

TEST_F(StatsTest, StreakCrossesMonthYearAndLeapDay) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(2024, 2, 28, 10);
  s.addMinutes(2024, 2, 29, 10);
  s.addMinutes(2024, 3, 1, 10);
  EXPECT_EQ(s.getStreak(2024, 3, 1), 3);

  READING_STATS_STORE = ReadingStatsStore{};
  s.addMinutes(2025, 12, 31, 10);
  s.addMinutes(2026, 1, 1, 10);
  EXPECT_EQ(s.getStreak(2026, 1, 1), 2);
}

TEST_F(StatsTest, SameDayAccumulatesRatherThanDuplicating) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 8, 10);
  s.addMinutes(Y, M, 8, 5);
  EXPECT_EQ(s.getDaysRead(), 1);
  EXPECT_EQ(s.getMinutesForDay(Y, M, 8), 15);
}

// Only a backwards clock jump produces this, but the streak passes assume sorted order.
TEST_F(StatsTest, OutOfOrderDaysStillSortCorrectly) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 8, 10);
  s.addMinutes(Y, M, 6, 10);
  s.addMinutes(Y, M, 7, 10);
  EXPECT_EQ(s.getStreak(Y, M, 8), 3);
  EXPECT_EQ(s.getLongestStreak(), 3);
}

TEST_F(StatsTest, EmptyStoreClaimsNothing) {
  auto& s = READING_STATS_STORE;
  EXPECT_EQ(s.getStreak(Y, M, 8), 0);
  EXPECT_EQ(s.getLongestStreak(), 0);
  EXPECT_EQ(s.getDaysRead(), 0);
}

// A week of saturated days exceeds a uint16; the sum must clamp, not wrap to a small number.
TEST_F(StatsTest, WeekMinutesSaturateInsteadOfWrapping) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 3; d <= 8; d++) s.addMinutes(Y, M, d, UINT16_MAX);
  EXPECT_EQ(s.getMinutesThisWeek(Y, M, 8), UINT16_MAX);
}

// The week runs Monday to today. 2026-10-04 is a Sunday, so all seven days count; the weekday
// was once computed a day late, which made Sunday a Monday and the week a single day.
TEST_F(StatsTest, WeekMinutesCoverMondayThroughToday) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(2026, 9, 27, 100);  // the Sunday before: last week
  for (uint8_t d = 28; d <= 30; d++) s.addMinutes(2026, 9, d, 10);
  for (uint8_t d = 1; d <= 4; d++) s.addMinutes(2026, 10, d, 10);
  EXPECT_EQ(s.getMinutesThisWeek(2026, 10, 4), 70);
  EXPECT_EQ(s.getMinutesThisWeek(2026, 9, 28), 10);  // a Monday: itself only
  s.addLanguageMinutes("zh", 5, 2026, 9, 28);
  s.addLanguageMinutes("zh", 5, 2026, 10, 4);
  EXPECT_EQ(s.getMinutesThisWeek("zh", 2026, 10, 4), 10);
}

// The history used to be a 365-entry ring, which silently forgot the year before last.
TEST_F(StatsTest, HistoryBeyond365DaysSurvivesAndRoundTrips) {
  auto& s = READING_STATS_STORE;
  constexpr int total = 500;
  for (int i = total - 1; i >= 0; i--) {
    int y = Y, m = M, d = 8 - i;
    while (d < 1) {
      if (--m < 1) {
        m = 12;
        y--;
      }
      static const int dm[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
      d += (m == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) ? 29 : dm[m];
    }
    s.addMinutes(static_cast<uint16_t>(y), static_cast<uint8_t>(m), static_cast<uint8_t>(d), 10);
  }
  EXPECT_EQ(s.getDaysRead(), total);
  EXPECT_EQ(s.getStreak(Y, M, 8), total);

  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getDaysRead(), total);
  EXPECT_EQ(s.getStreak(Y, M, 8), total);
  EXPECT_EQ(s.getMinutesForDay(2025, 8, 8), 10);  // well outside the old window
}

// A file longer than the in-memory cap must keep its NEWEST entries and leave the file
// position correct, so the blocks after the day records still parse.
TEST_F(StatsTest, OverlongHistoryKeepsTheRecentTailAndStaysAligned) {
  auto& s = READING_STATS_STORE;
  constexpr size_t over = 4200;  // > MAX_DAYS (3650)
  for (size_t i = 0; i < over; i++) {
    // Spread across years so every date is distinct; the exact dates do not matter.
    const auto y = static_cast<uint16_t>(2020 + i / 360);
    const auto m = static_cast<uint8_t>((i % 12) + 1);
    const auto d = static_cast<uint8_t>((i % 28) + 1);
    s.addMinutes(y, m, d, 1);
  }
  s.markBookFinished("/after/the/day/block.epub");
  s.addLanguageMinutes("ja", 7, 2026, 8, 8);
  ASSERT_TRUE(s.saveToFile());

  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_LE(s.getDaysRead(), 3650) << "must not hold more than the memory cap";
  EXPECT_GT(s.getDaysRead(), 0);
  // The blocks written after the day records must still be readable, which only holds if the
  // discarded records were consumed rather than skipped by clamping the count.
  EXPECT_EQ(s.getBooksFinished(), 1);
  EXPECT_EQ(s.getTotalMinutes("ja"), 7u);
}

TEST_F(StatsTest, BookHistoryLongerThanTheCapKeepsTheNewest) {
  const char* path = "/Japanese/long.epub";
  BookStats b;
  ASSERT_TRUE(b.load(path));
  constexpr size_t over = 2100;  // > BookStats::MAX_DAYS (2000)
  for (size_t i = 0; i < over; i++) {
    const auto y = static_cast<uint16_t>(2020 + i / 360);
    const auto m = static_cast<uint8_t>((i % 12) + 1);
    const auto d = static_cast<uint8_t>((i % 28) + 1);
    b.recordMinutes(y, m, d, 1);
  }
  ASSERT_TRUE(b.save());
  ASSERT_TRUE(b.load(path));

  const auto& days = b.getDays();
  EXPECT_LE(days.size(), BookStats::MAX_DAYS);
  ASSERT_FALSE(days.empty());
  // Sorted, so the kept tail must end at the latest date recorded.
  EXPECT_EQ(days.back().year, 2025);
}

TEST_F(StatsTest, LanguagesAreListedMostReadFirst) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 5; d <= 8; d++) s.addLanguageMinutes("ja", 20, Y, M, d);
  s.addLanguageMinutes("en", 10, Y, M, 6);
  s.addLanguageMinutes("en", 10, Y, M, 8);
  s.addLanguageMinutes("", 7, Y, M, 8);  // untagged books get their own bucket

  std::vector<ReadingStatsStore::LanguageSummary> langs;
  s.getLanguages(langs);
  ASSERT_EQ(langs.size(), 3u);
  EXPECT_STREQ(langs[0].code, "ja");
  EXPECT_EQ(langs[0].minutes, 80u);
  EXPECT_STREQ(langs[1].code, "en");
  EXPECT_EQ(langs[2].code[0], '\0');
}

TEST_F(StatsTest, PerLanguageStreaksAreIndependent) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 5; d <= 8; d++) s.addLanguageMinutes("ja", 20, Y, M, d);
  s.addLanguageMinutes("en", 10, Y, M, 6);
  s.addLanguageMinutes("en", 10, Y, M, 8);

  EXPECT_EQ(s.getStreak("ja", Y, M, 8), 4);
  EXPECT_EQ(s.getStreak("en", Y, M, 8), 1);
  EXPECT_EQ(s.getLongestStreak("ja"), 4);
  EXPECT_EQ(s.getDaysRead("ja"), 4);
  EXPECT_EQ(s.getDaysRead("en"), 2);

  bool st[32];
  s.getMonthStatus("en", Y, M, st);
  EXPECT_TRUE(st[6] && st[8]);
  EXPECT_FALSE(st[5] || st[7]);  // ja-only days stay clear
}

// Region subtags and country-code aliases must not open a second bucket for one language.
TEST_F(StatsTest, LanguageTagsNormaliseToOneBucket) {
  auto& s = READING_STATS_STORE;
  s.addLanguageMinutes("ja", 10, Y, M, 8);
  s.addLanguageMinutes("ja-JP", 5, Y, M, 8);
  s.addLanguageMinutes("JP", 5, Y, M, 8);

  std::vector<ReadingStatsStore::LanguageSummary> langs;
  s.getLanguages(langs);
  EXPECT_EQ(langs.size(), 1u);
  EXPECT_EQ(s.getTotalMinutes("ja"), 20u);
}

TEST_F(StatsTest, LanguageHistoryBeyond512EntriesSurvives) {
  auto& s = READING_STATS_STORE;
  for (int i = 0; i < 700; i++) {
    s.addLanguageMinutes("ja", 5, Y, 1, 1);  // one day, accumulating
    s.addLanguageMinutes("en", 5, static_cast<uint16_t>(2020 + i / 300), 1, static_cast<uint8_t>((i % 28) + 1));
  }
  EXPECT_EQ(s.getTotalMinutes("ja"), 3500u);
  ASSERT_TRUE(s.saveToFile());
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes("ja"), 3500u);
}

// The tabs feed this whatever the store holds; a region subtag must not lose the name.
TEST_F(StatsTest, LanguageNameIgnoresRegionSubtagAndCase) {
  EXPECT_STRNE(I18n::languageNameForCode("ja"), nullptr);
  EXPECT_STREQ(I18n::languageNameForCode("ja-JP"), I18n::languageNameForCode("ja"));
  EXPECT_STREQ(I18n::languageNameForCode("JA"), I18n::languageNameForCode("ja"));
  EXPECT_STREQ(I18n::languageNameForCode("pt_BR"), I18n::languageNameForCode("pt"));
  // A language with no shipped UI must report a miss, not fall back to English.
  EXPECT_EQ(I18n::languageNameForCode("xx"), nullptr);
  // Chinese has two script UIs but one stats bucket: a shared endonym rather than a miss.
  EXPECT_STREQ(I18n::languageNameForCode("zh-Hant"), I18n::languageNameForCode("zh"));
  EXPECT_STRNE(I18n::languageNameForCode("zh"), nullptr);
  EXPECT_STRNE(I18n::languageNameForCode("yue"), nullptr);
  EXPECT_EQ(I18n::languageNameForCode(""), nullptr);
}

// ---- BookStats ----

TEST_F(StatsTest, BookWithNoHistoryLoadsCleanly) {
  BookStats b;
  EXPECT_TRUE(b.load("/Japanese/test.epub"));
  EXPECT_EQ(b.getSessions(), 0u);
  EXPECT_EQ(b.getDaysRead(), 0);
}

TEST_F(StatsTest, SessionsCountOpeningsNotHeartbeats) {
  const char* path = "/Japanese/test.epub";
  ASSERT_TRUE(readSession(path));

  BookStats b;
  ASSERT_TRUE(b.load(path));
  b.recordMinutes(Y, M, 8, 5);
  b.recordMinutes(Y, M, 8, 5);
  b.recordMinutes(Y, M, 8, 5);
  ASSERT_TRUE(b.save());

  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 1u) << "flush heartbeats must not count as sessions";
  EXPECT_EQ(b.getTotalMinutes(), 15u);
  EXPECT_EQ(b.getDaysRead(), 1);

  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 2u) << "reopening the same day counts again";
  EXPECT_EQ(b.getDaysRead(), 1);
}

// A wake into the open book that leaves without reading: the reader calls recordOpen only.
TEST_F(StatsTest, OpenWithoutReadingIsNotASession) {
  const char* path = "/Japanese/wake.epub";
  ASSERT_TRUE(BookStats::recordOpen(path));
  EXPECT_FALSE(std::filesystem::exists(testRoot() + BookStats::filePathFor(path))) << "nothing new to write";
  BookStats b;
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 0u);

  ASSERT_TRUE(BookStats::recordSession(path));
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 1u);
  EXPECT_FALSE(BookStats::recordSession(""));
}

// A session earned by a page turn with no minute banked stays in the average's divisor.
TEST_F(StatsTest, ZeroMinuteOpenStillCounts) {
  const char* path = "/Japanese/avg.epub";
  ASSERT_TRUE(readSession(path));
  BookStats b;
  ASSERT_TRUE(b.load(path));
  b.recordMinutes(Y, M, 8, 15);
  ASSERT_TRUE(b.save());

  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 3u);
  EXPECT_EQ(b.getAverageSessionMinutes(), 5u);
}

TEST_F(StatsTest, BookRejectsUnsetClockAndSeparatesBooks) {
  BookStats b;
  ASSERT_TRUE(b.load("/Japanese/a.epub"));
  b.recordMinutes(Y, M, 8, 10);
  b.recordMinutes(1970, 1, 1, 30);
  EXPECT_EQ(b.getDaysRead(), 1) << "days recorded before the clock was set are misdated";

  BookStats other;
  ASSERT_TRUE(other.load("/Japanese/b.epub"));
  EXPECT_EQ(other.getSessions(), 0u);
  EXPECT_EQ(other.getTotalMinutes(), 0u);
}

// An older layout must reset rather than error, or the screen stays blank with no way back.
TEST_F(StatsTest, OldFormatFileIsTreatedAsNoHistory) {
  const char* path = "/Japanese/ver.epub";
  ASSERT_TRUE(readSession(path));

  const std::string f = testRoot() + BookStats::filePathFor(path);
  FILE* fp = fopen(f.c_str(), "r+b");
  ASSERT_NE(fp, nullptr);
  ASSERT_EQ(fseek(fp, 4, SEEK_SET), 0);
  const unsigned char v1 = 1;
  ASSERT_EQ(fwrite(&v1, 1, 1, fp), 1u);
  fclose(fp);

  BookStats b;
  EXPECT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 0u);
}

// save() trims by keeping the tail, so the order must hold even after a backwards clock jump.
TEST_F(StatsTest, BookDaysStaySortedWhenRecordedOutOfOrder) {
  const char* path = "/Japanese/order.epub";
  BookStats b;
  ASSERT_TRUE(b.load(path));
  b.recordMinutes(Y, M, 8, 10);
  b.recordMinutes(Y, M, 3, 10);  // clock jumped back
  b.recordMinutes(Y, M, 5, 10);
  ASSERT_TRUE(b.save());
  ASSERT_TRUE(b.load(path));

  const auto& days = b.getDays();
  ASSERT_EQ(days.size(), 3u);
  EXPECT_EQ(days[0].day, 3);
  EXPECT_EQ(days[1].day, 5);
  EXPECT_EQ(days[2].day, 8);
  EXPECT_EQ(b.getTotalMinutes(), 30u);
}

TEST_F(StatsTest, MonthViewMarksOnlyDaysRead) {
  BookStats b;
  ASSERT_TRUE(b.load("/Japanese/cal.epub"));
  b.recordMinutes(Y, M, 8, 10);
  b.recordMinutes(Y, M, 9, 20);

  bool st[32];
  b.getMonthStatus(Y, M, st);
  EXPECT_TRUE(st[8] && st[9]);
  EXPECT_FALSE(st[7] || st[10]);
  EXPECT_EQ(b.getDaysReadInMonth(Y, M), 2);
  EXPECT_EQ(b.getDaysReadInMonth(Y, 7), 0);
}

TEST_F(StatsTest, DictionaryCountersPersistAlongsideHistory) {
  const char* path = "/Japanese/count.epub";
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(BookStats::addCounts(path, 12, 0));
  ASSERT_TRUE(BookStats::addCounts(path, 0, 1));
  ASSERT_TRUE(BookStats::addCounts(path, 3, 2));
  EXPECT_FALSE(BookStats::addCounts(path, 0, 0)) << "nothing to add, nothing written";

  BookStats b;
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getLookups(), 15u);
  EXPECT_EQ(b.getSentencesSaved(), 3u);
  EXPECT_EQ(b.getSessions(), 1u) << "adding counts must not disturb the sessions";

  b.recordMinutes(Y, M, 8, 5);
  ASSERT_TRUE(b.save());
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getLookups(), 15u) << "a minutes save keeps the counters";
  EXPECT_EQ(b.getTotalMinutes(), 5u);
}

// v2 files predate the counters: they keep their history and start the counters at zero.
TEST_F(StatsTest, Version2FileLoadsWithZeroCounters) {
  const char* path = "/Japanese/v2.epub";
  const std::string file = testRoot() + BookStats::filePathFor(path);
  const std::string stored(path);
  std::string bytes = "BKST";
  bytes += static_cast<char>(2);
  const uint32_t sessions = 4, dayCount = 1;
  const auto pathLen = static_cast<uint16_t>(stored.size());
  bytes.append(reinterpret_cast<const char*>(&sessions), 4);
  bytes.append(reinterpret_cast<const char*>(&dayCount), 4);
  bytes.append(reinterpret_cast<const char*>(&pathLen), 2);
  bytes += stored;
  const uint16_t year = Y, minutes = 20;
  bytes.append(reinterpret_cast<const char*>(&year), 2);
  bytes += static_cast<char>(M);
  bytes += static_cast<char>(8);
  bytes.append(reinterpret_cast<const char*>(&minutes), 2);

  readSession("/Japanese/mkdir.epub");  // creates the stats folder
  FILE* fp = fopen(file.c_str(), "wb");
  ASSERT_NE(fp, nullptr);
  ASSERT_EQ(fwrite(bytes.data(), 1, bytes.size(), fp), bytes.size());
  fclose(fp);

  BookStats b;
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getSessions(), 4u);
  EXPECT_EQ(b.getTotalMinutes(), 20u);
  EXPECT_EQ(b.getLookups(), 0u);
  EXPECT_EQ(b.getSentencesSaved(), 0u);
}

// The stamp tells how long the read took: its time and its reading days up to the finish. A reopening
// after the finish day adds nothing to it.
TEST_F(StatsTest, ReadUntilTheFinish) {
  BookStats b;
  ASSERT_TRUE(b.load("/Japanese/span.epub"));
  uint32_t minutes = 1;
  int days = 1;
  b.readUntil(2026, 10, 24, minutes, days);
  EXPECT_EQ(minutes, 0u);
  EXPECT_EQ(days, 0);
  b.recordMinutes(2026, 10, 20, 300);
  b.recordMinutes(2026, 10, 22, 400);
  b.recordMinutes(2026, 10, 24, 635);
  b.recordMinutes(2026, 10, 27, 3);  // reopened after finishing
  b.readUntil(2026, 10, 24, minutes, days);
  EXPECT_EQ(minutes, 1335u);
  EXPECT_EQ(days, 3) << "the 20th, 22nd and 24th: days read, not the span";
  b.readUntil(2027, 3, 2, minutes, days);
  EXPECT_EQ(days, 4);
}

// Every device's history (bookactivity) shows on top of this card's: the server's earlier start, another
// device's opens as reading days, the larger time per day. It is never saved into this card's file.
TEST_F(StatsTest, EveryDeviceHistoryShowsButIsNeverSaved) {
  const std::string path = "/Japanese/everywhere.epub";
  {
    BookStats b;
    ASSERT_TRUE(b.load(path.c_str()));
    b.recordMinutes(2026, 10, 23, 3);
    b.recordMinutes(2026, 10, 24, 8);
    ASSERT_TRUE(b.save());
  }
  const auto fileBefore = std::filesystem::file_size(testRoot() + BookStats::filePathFor(path.c_str()));

  bookactivity::Writer w;
  ASSERT_TRUE(w.begin());
  const BookDay other[] = {{2026, 5, 24, 0}, {2026, 7, 1, 0}, {2026, 10, 24, 20}};
  ASSERT_TRUE(w.addBook({bookNameHash("x.epub", 6), {2026, 1, 1, 0}, {}}, other, 1));  // another book
  ASSERT_TRUE(w.addBook({bookNameHash(path.data(), path.size()), {2026, 5, 24, 0}, {2026, 11, 3, 0}}, other, 3));
  ASSERT_TRUE(w.commit());

  bookactivity::Book book;
  std::vector<BookDay> days;
  ASSERT_TRUE(bookactivity::find(path, book, days));
  EXPECT_EQ(book.started.month, 5);
  EXPECT_EQ(book.finished.day, 3);
  ASSERT_EQ(days.size(), 3u);
  EXPECT_FALSE(bookactivity::find("/Japanese/never-synced.epub", book, days));

  BookStats b;
  ASSERT_TRUE(b.load(path.c_str()));
  ASSERT_TRUE(bookactivity::find(path, book, days));
  b.showEveryDevice(book.started, days);
  uint32_t minutes = 0;
  int read = 0;
  b.readUntil(2026, 11, 3, minutes, read);
  EXPECT_EQ(read, 4) << "24 May and 1 Jul (opened elsewhere), 23 and 24 Oct";
  EXPECT_EQ(minutes, 23u) << "3 + max(8, 20)";
  EXPECT_EQ(b.getDays().front().month, 5) << "started when another device first opened it";

  EXPECT_FALSE(b.save());
  EXPECT_EQ(std::filesystem::file_size(testRoot() + BookStats::filePathFor(path.c_str())), fileBefore);
}

// What the reader records goes to the journal; a load replays it, and compact() folds it into the
// stats file. Either way the result must equal applying the same changes in memory.
TEST_F(StatsTest, JournalReplaysAndCompactsLikeInMemoryUpdates) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 1, 10);
  s.addBookMinutes("/a.epub", "ja", 10, Y, M, 1);
  s.addLanguageMinutes("ja", 10, Y, M, 1);
  ASSERT_TRUE(s.saveToFile());

  std::vector<ReadingStatsStore::Change> changes(4);
  changes[0] = {Y, M, 3, 5, "/b.epub", "en", nullptr};
  changes[1] = {Y, M, 2, 7, "/c.epub", "ja-JP", nullptr};  // an earlier day than the last
  changes[2].finishedPath = "/b.epub";
  changes[3] = {Y, M, 3, 4, "/a.epub", "", "/a.epub"};

  // Reference: the same changes applied in memory.
  ReadingStatsStore ref;
  ASSERT_TRUE(ref.loadFromFile());
  for (const auto& c : changes) {
    if (c.minutes) {
      ref.addMinutes(c.year, c.month, c.day, c.minutes);
      ref.addBookMinutes(c.bookPath, c.language, c.minutes, c.year, c.month, c.day);
      ref.addLanguageMinutes(c.language, c.minutes, c.year, c.month, c.day);
    }
    if (c.finishedPath) ref.markBookFinished(c.finishedPath);
  }

  READING_STATS_STORE = ReadingStatsStore{};
  for (const auto& c : changes) ASSERT_TRUE(s.record(c));
  const auto same = [&ref](const ReadingStatsStore& st) {
    EXPECT_EQ(st.getTotalMinutes(), ref.getTotalMinutes());
    EXPECT_EQ(st.getDaysRead(), ref.getDaysRead());
    EXPECT_EQ(st.getBooksFinished(), ref.getBooksFinished());
    EXPECT_EQ(st.getTotalMinutes("ja"), ref.getTotalMinutes("ja"));
    EXPECT_EQ(st.getTotalMinutes("en"), ref.getTotalMinutes("en"));
    EXPECT_EQ(st.getBooks().size(), ref.getBooks().size());
  };
  ASSERT_TRUE(s.loadFromFile());  // file + journal replay
  same(s);
  s.release();

  ASSERT_TRUE(s.compact());
  EXPECT_FALSE(std::filesystem::exists(testRoot() + sdsystem::path("reading_stats.log")));
  ASSERT_TRUE(s.loadFromFile());  // file alone now
  same(s);
}

// A record cut short by a power loss is ignored; the ones before it still count.
TEST_F(StatsTest, TornJournalTailIsIgnored) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 5, 12, "/a.epub", "ja", nullptr}));
  {
    std::ofstream log(testRoot() + sdsystem::path("reading_stats.log"), std::ios::binary | std::ios::app);
    const char torn[] = {static_cast<char>(0xA5), 0x07, 0x00};
    log.write(torn, sizeof(torn));
  }
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 12u);
}

// An empty stats file (a save cut off before its first byte) is no history, not a reason to stop
// recording.
TEST_F(StatsTest, EmptyStatsFileStillTakesTheJournal) {
  auto& s = READING_STATS_STORE;
  {
    std::ofstream(testRoot() + sdsystem::path("reading_stats.bin"), std::ios::binary);
  }
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/a.epub", "en", nullptr}));
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 9u);
}

// ja, then en, then ja again on one day is one ja record, not two.
TEST_F(StatsTest, SameDayLanguageReturnMergesIntoItsRecord) {
  auto& s = READING_STATS_STORE;
  s.addLanguageMinutes("ja", 10, Y, M, 5);
  s.addLanguageMinutes("en", 5, Y, M, 5);
  s.addLanguageMinutes("ja", 3, Y, M, 5);
  EXPECT_EQ(s.getLanguageDays().size(), 2u);
  EXPECT_EQ(s.getMinutesForDay("ja", Y, M, 5), 13);
}

// summarize() streams the file and journal; it must agree with the getters over the loaded tables.
TEST_F(StatsTest, SummaryMatchesTheLoadedTables) {
  auto& s = READING_STATS_STORE;
  for (uint8_t d = 1; d <= 6; d++) s.addMinutes(Y, M, d, 10);
  s.addBookMinutes("/a.epub", "ja", 30, Y, M, 3);
  s.addBookMinutes("/b.epub", "en", 30, Y, M, 6);
  s.addLanguageMinutes("ja", 30, Y, M, 3);
  s.addLanguageMinutes("en", 30, Y, M, 6);
  s.markBookFinished("/a.epub");
  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.record({Y, M, 7, 15, "/b.epub", "en", nullptr}));
  ASSERT_TRUE(s.record({Y, M, 8, 20, "/c.epub", "ja-JP", "/c.epub"}));
  ASSERT_TRUE(s.record({Y, M, 8, 0, nullptr, nullptr, "/b.epub"}));

  const ReadingStatsStore::Summary sum = s.summarize(Y, M, 8, "ja");
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(sum.streak, s.getStreak(Y, M, 8));
  EXPECT_EQ(sum.booksFinished, s.getBooksFinished());
  EXPECT_EQ(sum.languageBooksFinished, s.getBooksFinished("ja"));
  EXPECT_EQ(sum.streak, 8);
  EXPECT_EQ(sum.booksFinished, 3);
  EXPECT_EQ(sum.languageBooksFinished, 2);
}

// A fold whose journal removal never happened (power loss) must not count the journal again, and
// a new journal that starts with the same record must still count.
TEST_F(StatsTest, FoldedJournalIsNotCountedTwice) {
  auto& s = READING_STATS_STORE;
  const std::string log = testRoot() + sdsystem::path("reading_stats.log");
  ASSERT_TRUE(s.record({Y, M, 5, 10, "/a.epub", "ja", nullptr}));
  std::filesystem::copy_file(log, log + ".keep");
  ASSERT_TRUE(s.compact());
  std::filesystem::rename(log + ".keep", log);  // as if the removal was cut off
  ASSERT_TRUE(s.compact());
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 10u);
  s.release();

  std::filesystem::remove(log);
  ASSERT_TRUE(s.record({Y, M, 5, 10, "/a.epub", "ja", nullptr}));  // identical record, new journal
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 20u);
}

// A save interrupted between removing the old file and renaming the new one leaves only the
// complete temp file; it is adopted, not overwritten.
TEST_F(StatsTest, InterruptedSaveTempIsAdopted) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 1, 30);
  ASSERT_TRUE(s.saveToFile());
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::rename(bin, bin + ".tmp");
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.record({Y, M, 2, 5, "/a.epub", "en", nullptr}));
  ASSERT_TRUE(s.compact());
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 35u);
}

// A file shorter than its header is no history; recording carries on.
TEST_F(StatsTest, TruncatedHeaderIsNoHistory) {
  auto& s = READING_STATS_STORE;
  {
    std::ofstream bin(testRoot() + sdsystem::path("reading_stats.bin"), std::ios::binary);
    bin.write("\x04\x01", 2);
  }
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/a.epub", "en", nullptr}));
  ASSERT_TRUE(s.compact());
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 9u);
}

// A stats file whose bytes are another file's text (cross-linked clusters) is not stats: it is
// neither read as history nor rewritten, and the summary claims nothing from it.
TEST_F(StatsTest, TextFilledStatsFileIsLeftAlone) {
  auto& s = READING_STATS_STORE;
  const std::string text = R"({"openEpubPath":"/a.epub","pe":1})";
  const std::string path = testRoot() + sdsystem::path("reading_stats.bin");
  {
    std::ofstream bin(path, std::ios::binary);
    bin << text;
  }
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/a.epub", "en", "/a.epub"}));
  EXPECT_FALSE(s.compact());
  const auto summary = s.summarize(Y, M, 5, "en");
  EXPECT_LT(summary.booksFinished, 2u) << "header bytes must not be read as a count";
  std::ifstream in(path, std::ios::binary);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), text) << "the file must not be rewritten";
}

// A journal header cut short by a power loss is started over, so the records after it count.
TEST_F(StatsTest, TornJournalHeaderIsStartedOver) {
  auto& s = READING_STATS_STORE;
  {
    std::ofstream log(testRoot() + sdsystem::path("reading_stats.log"), std::ios::binary);
    log.write("\x5A\x01\x02", 3);
  }
  ASSERT_TRUE(s.record({Y, M, 5, 7, "/a.epub", "en", nullptr}));
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 7u);
}

// Server minutes raise a day to their value and never lower it: merging the same download twice,
// or one older than what the device recorded since, changes nothing.
TEST_F(StatsTest, MergeMinutesTakesTheLargerValue) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 5, 20);
  s.mergeMinutes(Y, M, 5, 30);
  s.mergeMinutes(Y, M, 5, 10);
  s.mergeMinutes(Y, M, 3, 15);  // a day the device never saw
  s.mergeMinutes(Y, M, 3, 15);
  EXPECT_EQ(s.getMinutesForDay(Y, M, 5), 30);
  EXPECT_EQ(s.getMinutesForDay(Y, M, 3), 15);
  EXPECT_EQ(s.getTotalMinutes(), 45u);
}

// A saved download is folded in by the next compact(), alongside the journal, and removed.
TEST_F(StatsTest, CompactMergesSavedDownload) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 1, 30);
  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.record({Y, M, 2, 5, "/a.epub", "en", nullptr}));
  ASSERT_TRUE(ReadingStatsStore::saveDownload({{Y, M, 1, 20}, {Y, M, 2, 12}, {Y, M, 4, 7}}));
  ASSERT_TRUE(s.compact());
  const std::string download = testRoot() + sdsystem::path("reading_stats_download.bin");
  EXPECT_FALSE(std::filesystem::exists(download));
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getMinutesForDay(Y, M, 1), 30);  // the device's own larger value stays
  EXPECT_EQ(s.getMinutesForDay(Y, M, 2), 12);  // the journal's 5, raised
  EXPECT_EQ(s.getMinutesForDay(Y, M, 4), 7);
  EXPECT_EQ(s.getTotalMinutes(), 49u);
  s.release();
  ASSERT_TRUE(s.compact());  // nothing left to fold: the journal is not replayed twice
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 49u);
}

namespace {
// Writes a per-book download as Refresh Stats would, as the ".new" file the next boot folds in.
void writeBookDownload(
    const std::vector<std::tuple<std::string, bool, uint32_t, const char*, std::vector<BookDay>>>& books,
    const bool increment = false) {
  bookdownload::Writer w;
  ASSERT_TRUE(w.begin(bookdownload::newPath(), increment));
  for (const auto& [name, finished, sessions, language, days] : books) {
    ASSERT_TRUE(w.beginBook(bookdownload::nameHash(name), finished, sessions, language));
    for (const auto& d : days) ASSERT_TRUE(w.addDay(d));
    ASSERT_TRUE(w.endBook());
  }
  ASSERT_TRUE(w.commit());
}
}  // namespace

// Boot folds the download into what the stats keep across books: a language's day is the sum of its
// books, and books finished elsewhere count, without being counted twice once finished here.
TEST_F(StatsTest, CompactFoldsBookDownload) {
  auto& s = READING_STATS_STORE;
  s.addLanguageMinutes("ja", 10, Y, M, 1);
  s.markBookFinished("/books/here.epub");
  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  writeBookDownload({
      {"a.epub", true, 3, "ja", {{Y, M, 1, 20}, {Y, M, 2, 5}}},
      {"b.epub", false, 1, "ja-JP", {{Y, M, 1, 15}}},
      {"here.epub", true, 2, "en", {}},            // already finished on this card
      {"scan.xtc", false, 1, "", {{Y, M, 2, 8}}},  // no language: the Unknown tab
  });
  ASSERT_TRUE(s.compact());
  EXPECT_FALSE(std::filesystem::exists(testRoot() + bookdownload::newPath()));
  EXPECT_TRUE(std::filesystem::exists(testRoot() + bookdownload::path()));  // kept for BookStats
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getMinutesForDay("ja", Y, M, 1), 35);  // 20 + 15, above the 10 recorded here
  EXPECT_EQ(s.getMinutesForDay("ja", Y, M, 2), 5);
  EXPECT_EQ(s.getMinutesForDay("", Y, M, 2), 8);
  EXPECT_EQ(s.getBooksFinished(), 2);  // here.epub, and a.epub from elsewhere
  // Finishing a.epub here replaces its stand-in rather than adding to it.
  s.markBookFinished("/books/a.epub");
  EXPECT_EQ(s.getBooksFinished(), 2);
  EXPECT_TRUE(s.isFinished("/books/a.epub"));
}

// A book on the card takes in its server days when loaded, keeping the larger value per day, and its
// first open since marks it finished if the server says so.
TEST_F(StatsTest, BookStatsTakeInDownload) {
  readSession("/books/a.epub");  // one local session, no days yet
  {
    BookStats b;
    ASSERT_TRUE(b.load("/books/a.epub"));
    b.recordMinutes(Y, M, 1, 30);
    ASSERT_TRUE(b.save());
  }
  writeBookDownload({{"a.epub", true, 4, "ja", {{Y, M, 1, 20}, {Y, M, 2, 12}}}});
  ASSERT_TRUE(READING_STATS_STORE.compact());

  BookStats plain;
  ASSERT_TRUE(plain.load("/books/a.epub"));  // a save's load leaves the server copy alone
  EXPECT_EQ(plain.getTotalMinutes(), 30u);
  BookStats b;
  ASSERT_TRUE(b.load("/books/a.epub", /*withServerCopy=*/true));
  EXPECT_EQ(b.getSessions(), 4u);
  EXPECT_EQ(b.getTotalMinutes(), 42u);  // 30 kept on the 1st, 12 added on the 2nd
  BookStats other;
  ASSERT_TRUE(other.load("/books/unknown.epub", /*withServerCopy=*/true));
  EXPECT_EQ(other.getTotalMinutes(), 0u);

  ASSERT_TRUE(readSession("/books/a.epub"));
  ASSERT_TRUE(READING_STATS_STORE.compact());
  ASSERT_TRUE(READING_STATS_STORE.loadFromFile());
  EXPECT_TRUE(READING_STATS_STORE.isFinished("/books/a.epub"));
  EXPECT_EQ(READING_STATS_STORE.getBooksFinished(), 1);  // its stand-in went
}

// A download of only the changed books replaces those books in the list the card has; the language
// tabs are rebuilt from the whole list, so an unchanged book's minutes still count.
TEST_F(StatsTest, IncrementalBookDownloadCombines) {
  auto& s = READING_STATS_STORE;
  writeBookDownload({
      {"a.epub", false, 1, "ja", {{Y, M, 1, 20}}},
      {"b.epub", false, 1, "ja", {{Y, M, 1, 10}}},
  });
  ASSERT_TRUE(s.compact());
  writeBookDownload({{"a.epub", true, 2, "ja", {{Y, M, 1, 25}, {Y, M, 2, 5}}}}, /*increment=*/true);
  ASSERT_TRUE(s.compact());
  EXPECT_FALSE(std::filesystem::exists(testRoot() + bookdownload::newPath()));
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getMinutesForDay("ja", Y, M, 1), 35);  // a's new 25 plus b's 10, kept from the old list
  EXPECT_EQ(s.getMinutesForDay("ja", Y, M, 2), 5);
  EXPECT_EQ(s.getBooksFinished(), 1);
  s.release();

  bookdownload::Book book;
  std::vector<BookDay> days;
  ASSERT_TRUE(bookdownload::find(bookdownload::nameHash("a.epub"), book, days));
  EXPECT_EQ(book.sessions, 2u);
  EXPECT_EQ(days.size(), 2u);
  EXPECT_TRUE(bookdownload::find(bookdownload::nameHash("b.epub"), book, days));
}

// The end-of-book screen records the finish, then asks whether it was a reopening of a finished book.
TEST_F(StatsTest, SummaryTellsAReopenedFinishedBook) {
  auto& s = READING_STATS_STORE;
  EXPECT_FALSE(s.summarize(Y, M, 5, "en", "/a.epub").alreadyFinished);  // asked before the first finish
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/a.epub", "en", "/a.epub"}));
  EXPECT_TRUE(s.summarize(Y, M, 6, "en", "/a.epub").alreadyFinished);  // in the journal

  ASSERT_TRUE(s.compact());
  EXPECT_TRUE(s.summarize(Y, M, 7, "en", "/a.epub").alreadyFinished);  // in the file

  const auto b = s.summarize(Y, M, 7, "en", "/b.epub");
  EXPECT_FALSE(b.alreadyFinished);
  EXPECT_EQ(b.booksFinished, 1u);
}

// The stamp's lookups and sentences stop at the finish: looking words up in a finished book later adds
// to the book's stats, not to its stamp.
TEST_F(StatsTest, FinishCountsStayAtTheFinish) {
  const char* path = "/Japanese/counted.epub";
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 6, 30));
  ASSERT_TRUE(BookStats::addCounts(path, 40, 3));
  BookStats b;
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 7, true, b));
  ASSERT_TRUE(BookStats::addCounts(path, 5, 1));  // reopened later
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 9, false, b));
  EXPECT_EQ(b.getLookups(), 45u);
  EXPECT_EQ(b.getLookupsAtFinish(), 40u);
  EXPECT_EQ(b.getSentencesAtFinish(), 3u);
}

// The 読了 stamp keeps the first finish day: later visits, flushes and counters must not move it.
TEST_F(StatsTest, FinishDayIsKeptAcrossReopens) {
  const char* path = "/Japanese/done.epub";
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 6, 30));
  BookStats b;
  uint16_t y = 0;
  uint8_t m = 0, d = 0;
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 7, true, b));
  ASSERT_TRUE(b.getFinishDay(y, m, d));
  EXPECT_EQ(d, 7);

  // Reopened the next day, after reading more and a dictionary lookup.
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 8, 5));
  ASSERT_TRUE(BookStats::addCounts(path, 1, 0));
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 8, false, b));
  ASSERT_TRUE(b.getFinishDay(y, m, d));
  EXPECT_EQ(d, 7);
  EXPECT_EQ(b.getTotalMinutes(), 35u);
  EXPECT_EQ(b.getLookups(), 1u);
}

// A book finished before dates were kept shows its last reading day before today, and nothing is stored.
TEST_F(StatsTest, BookFinishedEarlierShowsItsLastReadingDayUnsaved) {
  const char* path = "/Japanese/old.epub";
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 3, 20));
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 8, 5));  // read a little on reopening, before the end
  BookStats b;
  uint16_t y = 0;
  uint8_t m = 0, d = 0;
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 8, false, b));
  ASSERT_TRUE(b.getFinishDay(y, m, d));
  EXPECT_EQ(d, 3);

  ASSERT_TRUE(b.load(path));
  EXPECT_FALSE(b.getFinishDay(y, m, d)) << "a guessed day must not be saved";
}

// ---- Date display ----

TEST(DateFormat, PatternsPadAndCarryText) {
  char out[32];
  formatDate(out, sizeof(out), "DD.MM.YYYY", 2026, 3, 7);
  EXPECT_STREQ(out, "07.03.2026");
  formatDate(out, sizeof(out), "YYYY年M月D日", 2026, 3, 7);
  EXPECT_STREQ(out, "2026年3月7日");
  formatDate(out, sizeof(out), "N YYYY", 2026, 3, 1, "March");
  EXPECT_STREQ(out, "March 2026");
  formatDate(out, sizeof(out), "YYYY. N", 2026, 3, 1, "Március");
  EXPECT_STREQ(out, "2026. március") << "a month name mid-phrase is lowercased";
  formatDate(out, 6, "DD.MM.YYYY", 2026, 3, 7);
  EXPECT_STREQ(out, "07.03") << "truncates to fit";
}

// Every language's patterns use only known tokens and fit the stamp's 24-byte buffers.
TEST(DateFormat, EveryLanguageHasUsablePatterns) {
  auto& i18n = I18n::getInstance();
  for (uint8_t l = 0; l < static_cast<uint8_t>(Language::_COUNT); l++) {
    ASSERT_TRUE(i18n.setLanguage(static_cast<Language>(l)));
    char date[64], heading[64];
    formatDate(date, sizeof(date), tr(STR_DATE_FORMAT), 2026, 12, 31);
    formatDate(heading, sizeof(heading), tr(STR_MONTH_YEAR_FORMAT), 2026, 12, 1, tr(STR_MONTH_DEC));
    const char* code = i18n.getLanguageName(static_cast<Language>(l));
    EXPECT_NE(strstr(date, "2026"), nullptr) << code << ": " << date;
    EXPECT_NE(strstr(date, "31"), nullptr) << code << ": " << date;
    EXPECT_NE(strstr(date, "12"), nullptr) << code << ": " << date;
    EXPECT_EQ(strpbrk(date, "YMDN"), nullptr) << code << " left a token: " << date;
    EXPECT_LT(strlen(date), 24u) << code << ": " << date;
    // The stamp's dates sit inside its ring: CJK languages use the dotted hanko form there.
    char stamp[24];
    formatDate(stamp, sizeof(stamp), tr(STR_STAMP_DATE_FORMAT), 2026, 12, 31);
    EXPECT_EQ(strpbrk(stamp, "YMDN"), nullptr) << code << " left a token: " << stamp;
    EXPECT_LE(strlen(stamp), 14u) << code << ": " << stamp << " is too wide for the stamp";
    EXPECT_NE(strstr(heading, tr(STR_MONTH_DEC) + 1), nullptr)
        << code << ": " << heading;  // case of the first letter may change
    EXPECT_NE(strstr(heading, "2026"), nullptr) << code << ": " << heading;
  }
  i18n.setLanguage(Language::EN);
}

namespace {
// A digest as the server's overview would give it, answered on 2026-08-07 (day 9715 since 2000).
StatsDigest digest(const char* code, const std::vector<int>& readBack, const uint32_t readingDays,
                   const uint16_t longest, const uint16_t finished, const uint32_t minutes, const uint32_t week) {
  StatsDigest g{};
  strncpy(g.code, code, sizeof(g.code) - 1);
  g.anchorDay = 9715;
  g.days = 730;
  for (const int n : readBack) g.history[n >> 3] |= 1 << (n & 7);
  g.readingDays = readingDays;
  g.longestStreak = longest;
  g.booksFinished = finished;
  g.minutes = minutes;
  g.weekMinutes = week;
  return g;
}

constexpr uint32_t ACCOUNT = 0x1234567;

// The sync on the 7th: this card had read 10 minutes of Japanese that day and finished four books,
// uploaded them, then fetched the overview. Read on the 7th, 6th and 4th (bits 0, 1, 3) across
// devices; German only elsewhere.
void syncOnTheSeventh() {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 7, 10);
  s.addLanguageMinutes("ja", 10, Y, M, 7);
  for (const char* name : {"/a.epub", "/b.epub", "/c.epub", "/d.epub"}) s.markBookFinished(name);
  std::vector<AccountBaseline> baselines;
  s.accountBaselines(baselines);
  std::vector<StatsDigest> digests = {digest("", {0, 1, 3}, 40, 9, 3, 600, 100),
                                      digest("JA", {0, 1}, 10, 2, 1, 300, 50), digest("de", {3}, 5, 1, 0, 900, 0)};
  ASSERT_TRUE(ReadingStatsStore::saveAccount(digests, baselines, ACCOUNT));
}
}  // namespace

// With the account loaded, a day read on any device counts, and what this card reads after the sync
// adds on top of the server's numbers; without it, this card's own numbers.
TEST_F(StatsTest, AccountOverviewCountsEveryDevice) {
  auto& s = READING_STATS_STORE;
  syncOnTheSeventh();
  // After the sync: 5 more minutes on the 8th, a fifth book finished, and an XTC file (no language).
  s.addMinutes(Y, M, 8, 5);
  s.addLanguageMinutes("ja", 5, Y, M, 8);
  s.addLanguageMinutes("", 3, Y, M, 8);
  s.markBookFinished("/e.epub");
  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  {
    const ReadingStatsStore::Loaded stats(ACCOUNT);
    ASSERT_TRUE(stats.loaded());
    EXPECT_EQ(s.getStreak(Y, M, 8), 3);  // 8th here, 7th both, 6th elsewhere
    EXPECT_EQ(s.getStreak(Y, M, 9), 3);  // the 9th not read yet: the streak runs to yesterday
    EXPECT_EQ(s.getDaysRead(), 41);      // the 8th is new to the server
    EXPECT_EQ(s.getTotalMinutes(), 605u);
    EXPECT_EQ(s.getMinutesThisWeek(Y, M, 8), 105);
    EXPECT_EQ(s.getLongestStreak(), 9);
    EXPECT_EQ(s.getBooksFinished(), 4);  // the server's three, and the one finished since
    bool week[7];
    s.getWeekStatus(Y, M, 8, 5, week);
    const bool expected[7] = {false, true, false, true, true, true, false};
    EXPECT_TRUE(std::equal(week, week + 7, expected));
    EXPECT_EQ(s.getDaysReadInMonth(Y, M), 4);

    EXPECT_EQ(s.getStreak("ja", Y, M, 8), 3);
    EXPECT_EQ(s.getDaysRead("ja"), 11);
    EXPECT_EQ(s.getTotalMinutes("ja"), 305u);
    EXPECT_EQ(s.getMinutesThisWeek("ja", Y, M, 8), 55);
    EXPECT_EQ(s.getLongestStreak("ja"), 3);  // the run since the sync outgrew the server's 2
    std::vector<ReadingStatsStore::LanguageSummary> languages;
    s.getLanguages(languages);
    ASSERT_EQ(languages.size(), 3u);
    EXPECT_STREQ(languages[0].code, "de");  // read elsewhere, and most
    EXPECT_STREQ(languages[1].code, "ja");
  }
  const ReadingStatsStore::Loaded own;
  ASSERT_TRUE(own.loaded());
  EXPECT_EQ(s.getTotalMinutes(), 15u);
  EXPECT_EQ(s.getStreak(Y, M, 8), 2);
  EXPECT_EQ(s.getBooksFinished(), 5);
}

// Another account's overview is never shown.
TEST_F(StatsTest, AccountOverviewOfAnotherAccountIgnored) {
  auto& s = READING_STATS_STORE;
  syncOnTheSeventh();
  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  const ReadingStatsStore::Loaded stats(ACCOUNT + 2);
  ASSERT_TRUE(stats.loaded());
  EXPECT_EQ(s.getTotalMinutes(), 10u);
  EXPECT_EQ(s.getBooksFinished(), 4);
}

// A refresh's download folded in at boot is the server's data, not reading done here since the sync:
// the totals stay where they were.
TEST_F(StatsTest, AccountOverviewIgnoresFoldedDownload) {
  auto& s = READING_STATS_STORE;
  syncOnTheSeventh();
  ASSERT_TRUE(s.saveToFile());
  READING_STATS_STORE = ReadingStatsStore{};
  // Another CrossPoint reader on the account read 20 minutes on the 6th; the server counted them.
  ASSERT_TRUE(ReadingStatsStore::saveDownload({{Y, M, 6, 20}, {Y, M, 7, 10}}));
  ASSERT_TRUE(s.compact());
  const ReadingStatsStore::Loaded stats(ACCOUNT);
  ASSERT_TRUE(stats.loaded());
  EXPECT_EQ(s.getTotalMinutes(), 600u);
  EXPECT_EQ(s.getMinutesThisWeek(Y, M, 8), 100);
}

// A reopened finished book keeps the stamp number it got when it was finished, both while the finishes
// are still in the journal and once they are in the file: two Japanese books, an English one, a third
// Japanese one.
TEST_F(StatsTest, SummaryKeepsAReopenedBooksPlace) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/a.epub", "ja", "/a.epub"}));
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/b.epub", "ja", "/b.epub"}));
  ASSERT_TRUE(s.record({Y, M, 6, 9, "/e.epub", "en", "/e.epub"}));
  ASSERT_TRUE(s.record({Y, M, 7, 9, "/c.epub", "ja", "/c.epub"}));
  for (int pass = 0; pass < 2; pass++) {
    const auto newest = s.summarize(Y, M, 7, "ja", "/c.epub");
    EXPECT_EQ(newest.booksFinished, 4);
    EXPECT_EQ(newest.languageBooksFinished, 3);
    ASSERT_TRUE(s.record({Y, M, 8, 0, nullptr, nullptr, "/b.epub"}));  // reopened at its end
    const auto second = s.summarize(Y, M, 8, "ja", "/b.epub");
    EXPECT_EQ(second.booksFinished, 2);
    EXPECT_EQ(second.languageBooksFinished, 2);
    const auto first = s.summarize(Y, M, 8, "ja", "/a.epub");
    EXPECT_EQ(first.booksFinished, 1);
    EXPECT_EQ(first.languageBooksFinished, 1);
    ASSERT_TRUE(s.compact());  // the second pass reads the same from the file
  }
}

// A book finished on another device and brought in by a refresh counts as finished when this card
// reaches its end: no first finish is recorded, and it keeps the place its stand-in has.
TEST_F(StatsTest, SummaryKnowsABookFinishedElsewhere) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 1, 9, "/here.epub", "ja", "/here.epub"}));
  ASSERT_TRUE(s.compact());
  writeBookDownload({{"elsewhere.epub", true, 2, "ja", {{Y, M, 2, 20}}}});
  ASSERT_TRUE(s.compact());
  ASSERT_TRUE(s.record({Y, M, 3, 9, "/later.epub", "ja", "/later.epub"}));
  const auto sum = s.summarize(Y, M, 4, "ja", "/books/elsewhere.epub");
  EXPECT_TRUE(sum.listRead);
  EXPECT_TRUE(sum.alreadyFinished);
  EXPECT_EQ(sum.booksFinished, 2);
  EXPECT_EQ(sum.languageBooksFinished, 2);
}

// A book finished without any reading time still counts in its language: its finish carries it.
TEST_F(StatsTest, FinishWithoutReadingCountsInItsLanguage) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 1, 1, "/a.epub", "ja", "/a.epub"}));
  ReadingStatsStore::Change finishOnly{Y, M, 2, 0, "/b.epub", "ja", "/b.epub"};
  ASSERT_TRUE(s.record(finishOnly));
  for (int pass = 0; pass < 2; pass++) {
    const auto sum = s.summarize(Y, M, 2, "ja", "/b.epub");
    EXPECT_EQ(sum.booksFinished, 2);
    EXPECT_EQ(sum.languageBooksFinished, 2);
    ASSERT_TRUE(s.compact());  // the second pass reads the same from the file
  }
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getBooksFinished("ja"), 2);
  s.release();
}

// Mark as Unread takes a book off the finished list, from the journal and from the file, and its stand-in
// with it when it was finished on another device.
TEST_F(StatsTest, MarkedUnreadIsNoLongerFinished) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 1, 9, "/a.epub", "ja", "/a.epub"}));
  ASSERT_TRUE(s.record({Y, M, 2, 9, "/b.epub", "ja", "/b.epub"}));
  const ReadingStatsStore::Change unread{Y, M, 3, 0, "/a.epub", nullptr, "/a.epub", true};
  ASSERT_TRUE(s.record(unread));
  for (int pass = 0; pass < 2; pass++) {
    const auto a = s.summarize(Y, M, 3, "ja", "/a.epub");
    EXPECT_FALSE(a.alreadyFinished);
    EXPECT_EQ(s.summarize(Y, M, 3, "ja", "/c.epub").booksFinished, 1);
    ASSERT_TRUE(s.loadFromFile());
    EXPECT_FALSE(s.isFinished("/a.epub"));
    EXPECT_TRUE(s.isFinished("/b.epub"));
    EXPECT_EQ(s.getBooksFinished(), 1);
    EXPECT_EQ(s.getBooksFinished("ja"), 1);
    s.release();
    ASSERT_TRUE(s.compact());  // the second pass reads the same from the file
  }

  // Finished elsewhere, counted under its stand-in.
  writeBookDownload({{"elsewhere.epub", true, 2, "ja", {{Y, M, 2, 20}}}});
  ASSERT_TRUE(s.compact());
  EXPECT_TRUE(s.summarize(Y, M, 4, "ja", "/books/elsewhere.epub").alreadyFinished);
  const ReadingStatsStore::Change unreadElsewhere{
      Y, M, 4, 0, "/books/elsewhere.epub", nullptr, "/books/elsewhere.epub", true};
  ASSERT_TRUE(s.record(unreadElsewhere));
  EXPECT_FALSE(s.summarize(Y, M, 4, "ja", "/books/elsewhere.epub").alreadyFinished);
  EXPECT_EQ(s.summarize(Y, M, 4, "ja", "/c.epub").booksFinished, 1);
  ASSERT_TRUE(s.compact());
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getBooksFinished(), 1);
  s.release();
}

// Mark as Unread also forgets the book's finish day, so a later finish stores its own.
TEST_F(StatsTest, MarkedUnreadForgetsTheFinishDay) {
  const char* path = "/again.epub";
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 6, 30));
  BookStats b;
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 7, true, b));
  ASSERT_TRUE(BookStats::clearFinish(path));
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 9, true, b));
  uint16_t y = 0;
  uint8_t m = 0, d = 0;
  ASSERT_TRUE(b.getFinishDay(y, m, d));
  EXPECT_EQ(d, 9);
}

// Marked unread without a clock, the book still goes in the next stats upload: it takes the newest day.
TEST_F(StatsTest, UnreadWithoutClockStillUploads) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 1, 9, "/old.epub", "ja", "/old.epub"}));
  ASSERT_TRUE(s.record({Y, M, 5, 9, "/new.epub", "ja", nullptr}));
  const ReadingStatsStore::Change unread{0, 0, 0, 0, "/old.epub", nullptr, "/old.epub", true};
  ASSERT_TRUE(s.record(unread));
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_FALSE(s.isFinished("/old.epub"));
  int32_t oldDay = 0, newDay = 0;
  for (const auto& b : s.getBooks()) (b.path == "/old.epub" ? oldDay : newDay) = b.lastReadDay;
  EXPECT_EQ(oldDay, newDay);
  s.release();
}

// Minutes recorded with a time of day add up per bucket through the journal, survive compact(), and old
// records without one still count everywhere else.
TEST_F(StatsTest, TimeOfDayAddsUpThroughJournalAndCompact) {
  EXPECT_EQ(ReadingStatsStore::timeOfDay(5), 3);
  EXPECT_EQ(ReadingStatsStore::timeOfDay(6), 0);
  EXPECT_EQ(ReadingStatsStore::timeOfDay(12), 1);
  EXPECT_EQ(ReadingStatsStore::timeOfDay(18), 2);
  EXPECT_EQ(ReadingStatsStore::timeOfDay(23), 2);
  EXPECT_EQ(ReadingStatsStore::timeOfDay(0), 3);

  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change morning{Y, M, 5, 10, "/a.epub", "ja", nullptr};
  morning.timeOfDay = 0;
  ReadingStatsStore::Change night{Y, M, 5, 7, "/a.epub", "ja", nullptr};
  night.timeOfDay = 3;
  ASSERT_TRUE(s.record(morning));
  ASSERT_TRUE(s.record({Y, M, 6, 4, "/a.epub", "ja", nullptr}));  // no hour: counted, but in no bucket
  ASSERT_TRUE(s.record(night));
  ASSERT_TRUE(s.record(morning));

  const auto check = [&s] {
    EXPECT_EQ(s.getTotalMinutes(), 31u);
    EXPECT_EQ(s.getTimeOfDayMinutes(0), 20u);
    EXPECT_EQ(s.getTimeOfDayMinutes(1), 0u);
    EXPECT_EQ(s.getTimeOfDayMinutes(2), 0u);
    EXPECT_EQ(s.getTimeOfDayMinutes(3), 7u);
  };
  ASSERT_TRUE(s.loadFromFile());
  check();
  s.release();
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  check();
}

// Refresh Insights brings the account's time of day back as a base the card's own minutes add to, so a reset card
// neither uploads zeros over the history nor loses what it read before the refresh, and refreshing again or
// uploading before the fold never counts a minute twice.
TEST_F(StatsTest, DownloadedTimeOfDayBecomesTheBase) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change morning{Y, M, 5, 10, "/a.epub", "ja", nullptr};
  morning.timeOfDay = 0;
  ASSERT_TRUE(s.record(morning));  // a reset card, nothing uploaded from it yet
  const uint32_t server[4] = {100, 0, 0, 5};
  const uint32_t nothing[4] = {};
  ASSERT_TRUE(ReadingStatsStore::saveDownload({{Y, M, 4, 20}}, server, nothing));
  const uint32_t own[4] = {10, 0, 0, 0};
  uint32_t base[4] = {};
  ASSERT_TRUE(ReadingStatsStore::pendingDownloadBase(own, base));  // what an upload before the fold uses
  EXPECT_EQ(base[0] + own[0], 110u);
  EXPECT_EQ(base[3], 5u);
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTimeOfDayMinutes(0), 10u) << "own minutes stay this card's";
  EXPECT_EQ(s.getTimeOfDayBase(0), 100u);
  EXPECT_EQ(s.getTimeOfDayBase(3), 5u);
  s.release();

  // That 110 was uploaded (own 10 in it); a second download, before or after the fold, finds the same base.
  const uint32_t uploaded[4] = {110, 0, 0, 5};
  ASSERT_TRUE(ReadingStatsStore::saveDownload({}, uploaded, own));
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTimeOfDayBase(0) + s.getTimeOfDayMinutes(0), 110u);
}

TEST_F(StatsTest, TimeOfDayBaseCountsEachMinuteOnce) {
  constexpr uint32_t UNKNOWN = ReadingStatsStore::NO_UPLOAD_MARKER;
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(100, 0, 10), 100u);       // nothing uploaded: all own minutes new
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(110, 10, 10), 100u);      // own 10 already on the server
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(110, 10, 25), 100u);      // read 15 since the upload
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(80, 50, 50), 30u);        // another reader added 30
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(110, 110, 10), 110u);     // stats reset after an upload
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(110, UNKNOWN, 30), 80u);  // unknown: assume all on the server
  EXPECT_EQ(ReadingStatsStore::timeOfDayBaseFrom(5, UNKNOWN, 30), 0u);
}

// A save cut off inside the time-of-day block is not adopted: the journal, still on the card, holds those minutes.
TEST_F(StatsTest, TempFileWithoutItsTimeOfDayIsNotAdopted) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change night{Y, M, 5, 7, "/a.epub", "ja", nullptr};
  night.timeOfDay = 3;
  ASSERT_TRUE(s.record(night));
  ASSERT_TRUE(s.loadFromFile());
  ASSERT_TRUE(s.saveToFile());
  s.release();
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::rename(bin, bin + ".tmp");
  std::filesystem::resize_file(bin + ".tmp", std::filesystem::file_size(bin + ".tmp") - 32);
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTimeOfDayMinutes(3), 7u) << "replayed from the journal, not lost to the cut-off file";
  EXPECT_EQ(s.getTotalMinutes(), 7u);
}

// --- Page turns ------------------------------------------------------------------------------

// Pages go through the journal and compact() along with the minutes, and alone when no minute passed.
TEST_F(StatsTest, PagesAddUpThroughJournalAndCompact) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change read{Y, M, 5, 10, "/a.epub", "ja", nullptr};
  read.timeOfDay = 0;
  read.pages = 12;
  ASSERT_TRUE(s.record(read));
  ReadingStatsStore::Change brief{Y, M, 7, 0, "/a.epub", "ja", nullptr};
  brief.pages = 3;
  ASSERT_TRUE(s.record(brief));
  ReadingStatsStore::Change unopened{Y, M, 7, 0, "/new.epub", "ja", nullptr};
  unopened.pages = 70000;
  ASSERT_TRUE(s.record(unopened));
  ReadingStatsStore::Change undated;  // no clock yet
  undated.bookPath = "/a.epub";
  undated.pages = 1;
  ASSERT_TRUE(s.record(undated));

  const auto check = [&s] {
    EXPECT_EQ(s.getPagesTurned(), 70016u);
    EXPECT_EQ(s.getTotalMinutes(), 10u);
    EXPECT_EQ(s.getTimeOfDayMinutes(0), 10u);
    EXPECT_EQ(s.getDays().size(), 1u) << "pages alone are no reading day";
    ASSERT_EQ(s.getBooks().size(), 1u) << "nor a book without reading time";
    EXPECT_EQ(s.getBooks()[0].lastReadDay, ReadingStatsStore::dayNumber(Y, M, 7)) << "the next upload takes the book";
    EXPECT_EQ(s.getBooks()[0].language, "ja");
  };
  ASSERT_TRUE(s.loadFromFile());
  check();
  s.release();
  EXPECT_EQ(s.summarize(Y, M, 8, nullptr).streak, 0);
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  check();
  s.release();
  ASSERT_TRUE(s.compact());  // folded once only
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getPagesTurned(), 70016u);
}

// A stats file from before pages were counted loads whole and starts them at zero.
TEST_F(StatsTest, Version5StatsFileLoadsWithoutPages) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change night{Y, M, 5, 7, "/a.epub", "ja", "/a.epub"};
  night.timeOfDay = 3;
  ASSERT_TRUE(s.record(night));
  ASSERT_TRUE(s.compact());
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::resize_file(bin, std::filesystem::file_size(bin) - 28);
  {
    std::fstream f(bin, std::ios::in | std::ios::out | std::ios::binary);
    f.put(5);
  }
  READING_STATS_STORE = ReadingStatsStore{};
  EXPECT_EQ(s.summarize(Y, M, 5, "ja").booksFinished, 1);
  ASSERT_TRUE(s.compact());  // upgrades it
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 7u);
  EXPECT_EQ(s.getTimeOfDayMinutes(3), 7u);
  EXPECT_EQ(s.getBooksFinished(), 1);
  EXPECT_EQ(s.getPagesTurned(), 0u);
}

// A save cut off right before its page count is not adopted: the journal still has the pages.
TEST_F(StatsTest, TempFileWithoutItsPagesIsNotAdopted) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change read{Y, M, 5, 7, "/a.epub", "ja", nullptr};
  read.pages = 9;
  ASSERT_TRUE(s.record(read));
  ASSERT_TRUE(s.loadFromFile());
  ASSERT_TRUE(s.saveToFile());
  s.release();
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::rename(bin, bin + ".tmp");
  std::filesystem::resize_file(bin + ".tmp", std::filesystem::file_size(bin + ".tmp") - 28);
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getPagesTurned(), 9u);
}

// --- Characters read -------------------------------------------------------------------------

TEST_F(StatsTest, CharactersAddUpPerLanguageThroughJournalAndCompact) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change read{Y, M, 5, 10, "/a.epub", "ja-JP", nullptr};
  read.timeOfDay = 0;
  read.pages = 12;
  read.chars = 5000;
  read.charSeconds = 600;
  ASSERT_TRUE(s.record(read));
  read.minutes = 0;  // no whole minute
  ASSERT_TRUE(s.record(read));
  read.language = "zh";
  read.chars = 70000;
  ASSERT_TRUE(s.record(read));
  read.language = "en";  // measured in words
  ASSERT_TRUE(s.record(read));

  const auto check = [&s] {
    EXPECT_EQ(s.getCharsRead("ja").chars, 10000u);
    EXPECT_EQ(s.getCharsRead("ja").seconds, 1200u);
    EXPECT_EQ(s.getCharsRead("ja").perHour(), 30000u);
    EXPECT_EQ(s.getCharsRead("zh").chars, 70000u);
    EXPECT_EQ(s.getCharsRead("en").chars, 0u);
    EXPECT_EQ(s.getCharsRead(nullptr).chars, 80000u);
    EXPECT_EQ(s.getTotalMinutes(), 10u);
    EXPECT_EQ(s.getPagesTurned(), 48u);
    ASSERT_EQ(s.getBooks().size(), 1u);
    EXPECT_EQ(s.getBooks()[0].language, "ja-JP");
  };
  ASSERT_TRUE(s.loadFromFile());
  check();
  s.release();
  EXPECT_EQ(s.getCharsRead(nullptr).chars, 0u);
  EXPECT_EQ(s.summarize(Y, M, 5, "ja").streak, 1);
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
  EXPECT_EQ(s.summarize(Y, M, 5, "ja").streak, 1);
  ASSERT_TRUE(s.loadFromFile());
  check();
}

TEST_F(StatsTest, CharactersFollowTheBooksLanguageTag) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change read{Y, M, 5, 0, "/a.epub", "jpn", nullptr};
  read.chars = 100;
  read.charSeconds = 60;
  ASSERT_TRUE(s.record(read));
  read.language = "zho";
  read.chars = 20;
  ASSERT_TRUE(s.record(read));
  read.language = "yue";
  read.chars = 3;
  ASSERT_TRUE(s.record(read));
  read.language = "ko";
  ASSERT_TRUE(s.record(read));
  ASSERT_TRUE(s.compact());
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getCharsRead("ja").chars, 100u);
  EXPECT_EQ(s.getCharsRead("zh").chars, 20u);
  EXPECT_EQ(s.getCharsRead("yue").chars, 3u);
  EXPECT_EQ(s.getCharsRead(nullptr).seconds, 180u);
  EXPECT_TRUE(s.getDays().empty()) << "characters alone are no reading day";
}

TEST_F(StatsTest, Version6StatsFileLoadsWithoutCharacters) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change read{Y, M, 5, 7, "/a.epub", "ja", nullptr};
  read.pages = 9;
  ASSERT_TRUE(s.record(read));
  ASSERT_TRUE(s.compact());
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::resize_file(bin, std::filesystem::file_size(bin) - 24);
  {
    std::fstream f(bin, std::ios::in | std::ios::out | std::ios::binary);
    f.put(6);
  }
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.compact());  // upgrades it
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 7u);
  EXPECT_EQ(s.getPagesTurned(), 9u);
  EXPECT_EQ(s.getCharsRead(nullptr).chars, 0u);
}

TEST_F(StatsTest, TempFileWithoutItsCharactersIsNotAdopted) {
  auto& s = READING_STATS_STORE;
  ReadingStatsStore::Change read{Y, M, 5, 7, "/a.epub", "ja", nullptr};
  read.chars = 900;
  read.charSeconds = 400;
  ASSERT_TRUE(s.record(read));
  ASSERT_TRUE(s.loadFromFile());
  ASSERT_TRUE(s.saveToFile());
  s.release();
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::rename(bin, bin + ".tmp");
  std::filesystem::resize_file(bin + ".tmp", std::filesystem::file_size(bin + ".tmp") - 4);
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getCharsRead("ja").chars, 900u);
}

TEST_F(StatsTest, BookCharactersPersistAndStayThoseOfTheFinish) {
  const char* path = "/Japanese/chars.epub";
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 6, 30, 25, 12000, 1800));
  BookStats b;
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getCharsRead().chars, 12000u);
  EXPECT_EQ(b.getCharsRead().perHour(), 24000u);
  EXPECT_EQ(b.getCharsReadAtFinish().chars, 12000u);
  uint16_t y;
  uint8_t m, d;
  EXPECT_FALSE(b.getFinishDay(y, m, d));

  BookStats finished;
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 7, true, finished));
  EXPECT_EQ(finished.getCharsReadAtFinish().chars, 12000u);
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 8, 3, 1, 500, 60));  // read again
  ASSERT_TRUE(BookStats::movePath(path, "/Japanese/moved.epub"));
  ASSERT_TRUE(b.load("/Japanese/moved.epub"));
  EXPECT_EQ(b.getCharsRead().chars, 12500u);
  EXPECT_EQ(b.getCharsReadAtFinish().chars, 12000u);
  EXPECT_EQ(b.getPages(), 26u);

  ASSERT_TRUE(BookStats::clearFinish("/Japanese/moved.epub"));
  ASSERT_TRUE(b.load("/Japanese/moved.epub"));
  EXPECT_EQ(b.getCharsReadAtFinish().chars, 12500u);
}

// A book's pages live at the end of its history file, in every combination with a finish day and its counts.
TEST_F(StatsTest, BookPagesPersistAlongsideTheFinish) {
  const char* path = "/Japanese/pages.epub";
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 6, 30, 25));
  ASSERT_TRUE(BookStats::addMinutes(path, 0, 0, 0, 0, 4));  // no whole minute, no clock
  ASSERT_TRUE(BookStats::addCounts(path, 5, 2));
  BookStats b;
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getPages(), 29u);
  const uint32_t id = b.getPagesId();
  EXPECT_NE(id, 0u);
  EXPECT_EQ(b.getDaysRead(), 1);
  EXPECT_EQ(b.getTotalMinutes(), 30u);
  uint16_t y;
  uint8_t m, d;
  EXPECT_FALSE(b.getFinishDay(y, m, d));
  EXPECT_EQ(b.getLookupsAtFinish(), 5u);

  BookStats finished;
  ASSERT_TRUE(BookStats::recordFinish(path, Y, M, 7, true, finished));
  ASSERT_TRUE(BookStats::addCounts(path, 10, 0));
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 8, 3, 1));
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getPages(), 30u);
  ASSERT_TRUE(b.getFinishDay(y, m, d));
  EXPECT_EQ(d, 7);
  EXPECT_EQ(b.getLookups(), 15u);
  EXPECT_EQ(b.getLookupsAtFinish(), 5u) << "the counts stay those of the finish";

  ASSERT_TRUE(BookStats::clearFinish(path));  // Mark as Unread
  ASSERT_TRUE(b.load(path));
  EXPECT_EQ(b.getPages(), 30u);
  EXPECT_FALSE(b.getFinishDay(y, m, d));
  EXPECT_EQ(b.getLookupsAtFinish(), 15u);

  ASSERT_TRUE(BookStats::movePath(path, "/Japanese/moved.epub"));
  ASSERT_TRUE(b.load("/Japanese/moved.epub"));
  EXPECT_EQ(b.getPages(), 30u);
  EXPECT_EQ(b.getPagesId(), id) << "the uploads still know the count";

  ASSERT_TRUE(readSession("/English/other.epub"));
  ASSERT_TRUE(BookStats::addMinutes("/English/other.epub", Y, M, 8, 3, 7));
  ASSERT_TRUE(b.load("/English/other.epub"));
  EXPECT_NE(b.getPagesId(), id) << "another book has a count of its own";
}

// --- A book moved or renamed keeps its insights (issue #828) ---------------------------------

namespace {
// Reading time and a finish for `path`, folded into the stats file.
void readAndFinish(const char* path, const uint16_t minutes) {
  auto& s = READING_STATS_STORE;
  ASSERT_TRUE(s.record({Y, M, 5, minutes, path, "ja", path}));
  ASSERT_TRUE(s.compact());
  READING_STATS_STORE = ReadingStatsStore{};
}

uint32_t minutesOf(const std::string& path) {
  for (const auto& b : READING_STATS_STORE.getBooks()) {
    if (b.path == path) return b.minutesRead;
  }
  return 0;
}

// The book file itself, on the test card: a history whose book is there is not taken over.
void putBook(const std::string& path) {
  std::filesystem::create_directories(std::filesystem::path(testRoot() + path).parent_path());
  std::ofstream(testRoot() + path) << "book";
}
void removeBook(const std::string& path) { std::filesystem::remove(testRoot() + path); }

void openTwiceAndRead(const char* path) {
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(readSession(path));
  ASSERT_TRUE(BookStats::addMinutes(path, Y, M, 5, 30));
}
}  // namespace

TEST_F(StatsTest, RenamedBookKeepsReadingTimeAndFinish) {
  readAndFinish("/books/a.epub", 40);
  ASSERT_TRUE(ReadingStatsStore::renameBooks({{"/books/a.epub", "/read/a.epub"}}));
  const ReadingStatsStore::Loaded loaded;
  ASSERT_TRUE(loaded.loaded());
  EXPECT_EQ(minutesOf("/read/a.epub"), 40u);
  EXPECT_EQ(minutesOf("/books/a.epub"), 0u);
  EXPECT_TRUE(READING_STATS_STORE.isFinished("/read/a.epub"));
  EXPECT_FALSE(READING_STATS_STORE.isFinished("/books/a.epub"));
}

TEST_F(StatsTest, BookHistoryFollowsAMove) {
  openTwiceAndRead("/books/a.epub");
  ASSERT_TRUE(BookStats::movePath("/books/a.epub", "/read/a.epub"));
  EXPECT_FALSE(std::filesystem::exists(testRoot() + BookStats::filePathFor("/books/a.epub")));
  BookStats b;
  ASSERT_TRUE(b.load("/read/a.epub"));
  EXPECT_EQ(b.getSessions(), 2u);
  EXPECT_EQ(b.getTotalMinutes(), 30u);
}

TEST_F(StatsTest, MoveKeepsHistoryAlreadyAtTheNewPath) {
  putBook("/books/a.epub");
  openTwiceAndRead("/books/a.epub");
  ASSERT_TRUE(readSession("/read/a.epub"));
  EXPECT_FALSE(BookStats::movePath("/books/a.epub", "/read/a.epub"));
  BookStats b;
  ASSERT_TRUE(b.load("/read/a.epub"));
  EXPECT_EQ(b.getSessions(), 1u);
  ASSERT_TRUE(b.load("/books/a.epub"));
  EXPECT_EQ(b.getSessions(), 2u) << "nothing was lost";
}

// Moved over USB: the reader never saw the move. The first open at the new path takes the history
// of the same-named book that is gone.
TEST_F(StatsTest, HistoryFollowsABookMovedOutsideTheReader) {
  openTwiceAndRead("/books/a.epub");
  readAndFinish("/books/a.epub", 30);
  ASSERT_TRUE(readSession("/本/a.epub"));
  BookStats b;
  ASSERT_TRUE(b.load("/本/a.epub"));
  EXPECT_EQ(b.getSessions(), 3u);
  EXPECT_EQ(b.getTotalMinutes(), 30u);
  const ReadingStatsStore::Loaded loaded;
  ASSERT_TRUE(loaded.loaded());
  EXPECT_EQ(minutesOf("/本/a.epub"), 30u);
  EXPECT_TRUE(READING_STATS_STORE.isFinished("/本/a.epub"));
}

TEST_F(StatsTest, ACopyStartsItsOwnHistory) {
  putBook("/books/a.epub");  // the original stays
  openTwiceAndRead("/books/a.epub");
  ASSERT_TRUE(readSession("/copy/a.epub"));
  BookStats b;
  ASSERT_TRUE(b.load("/copy/a.epub"));
  EXPECT_EQ(b.getSessions(), 1u);
  ASSERT_TRUE(b.load("/books/a.epub"));
  EXPECT_EQ(b.getSessions(), 2u);
}

TEST_F(StatsTest, TwoGoneBooksOfTheSameNameAreNotGuessed) {
  putBook("/one/a.epub");
  putBook("/two/a.epub");
  openTwiceAndRead("/one/a.epub");
  openTwiceAndRead("/two/a.epub");
  removeBook("/one/a.epub");
  removeBook("/two/a.epub");
  ASSERT_TRUE(readSession("/three/a.epub"));
  BookStats b;
  ASSERT_TRUE(b.load("/three/a.epub"));
  EXPECT_EQ(b.getSessions(), 1u);
}

// --- Saves that fail or are cut off ----------------------------------------------------------

namespace {
constexpr const char* CUT_BOOK = "/Japanese/cut.epub";
std::string historyFile(const char* path) { return testRoot() + BookStats::filePathFor(path); }

uint32_t historyMinutes(const char* path) {
  BookStats b;
  return b.load(path) ? b.getTotalMinutes() : UINT32_MAX;
}
}  // namespace

TEST_F(StatsTest, FailedHistoryWriteKeepsTheOldHistory) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  HalFileTest::failNextWrite = true;
  EXPECT_FALSE(BookStats::addMinutes(CUT_BOOK, Y, M, 6, 5));
  EXPECT_EQ(historyMinutes(CUT_BOOK), 30u);
  EXPECT_FALSE(std::filesystem::exists(historyFile(CUT_BOOK) + ".tmp"));
}

// The card can refuse the last sector on close.
TEST_F(StatsTest, FailedHistoryCloseKeepsTheOldHistory) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  BookStats b;
  ASSERT_TRUE(b.load(CUT_BOOK));
  b.recordMinutes(Y, M, 6, 5);
  HalFileTest::failNextClose = true;
  EXPECT_FALSE(b.save());
  EXPECT_EQ(historyMinutes(CUT_BOOK), 30u);
}

TEST_F(StatsTest, FailedHistoryReplaceKeepsTheOldHistory) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  HalFileTest::failNextReplace = true;
  EXPECT_FALSE(BookStats::addMinutes(CUT_BOOK, Y, M, 6, 5));
  EXPECT_EQ(historyMinutes(CUT_BOOK), 30u);
}

// Every length a cut-off file can have: recording goes on, with the days that are still whole.
TEST_F(StatsTest, CutOffHistoryDoesNotStopRecording) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  const std::string file = historyFile(CUT_BOOK);
  std::filesystem::copy_file(file, testRoot() + "/whole");
  const auto size = std::filesystem::file_size(file);
  for (size_t length = 0; length < size; length++) {
    std::filesystem::copy_file(testRoot() + "/whole", file, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::resize_file(file, length);
    EXPECT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 6, 5)) << length;
    EXPECT_EQ(historyMinutes(CUT_BOOK), 5u) << length;
  }
}

TEST_F(StatsTest, HistoryWithAnImpossiblePathLengthDoesNotStopRecording) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  {
    std::fstream f(historyFile(CUT_BOOK), std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(13);
    f.write("\xFF\xFF", 2);
  }
  EXPECT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 6, 5));
  EXPECT_EQ(historyMinutes(CUT_BOOK), 5u);
}

// A read that fails now can work next time: the file stays as it is.
TEST_F(StatsTest, CardErrorLeavesTheHistoryAlone) {
  BookStats finish;
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  ASSERT_TRUE(BookStats::recordFinish(CUT_BOOK, Y, M, 6, true, finish));
  for (int reads = 0; reads < 6; reads++) {  // header in two parts, path, day, finish day, counts
    HalFileTest::readsUntilFailure = reads;
    EXPECT_FALSE(BookStats::addMinutes(CUT_BOOK, Y, M, 7, 5)) << reads;
    EXPECT_EQ(HalFileTest::readsUntilFailure, -1) << reads << ": the read did not happen";
    HalFileTest::readsUntilFailure = -1;
    BookStats b;
    ASSERT_TRUE(b.load(CUT_BOOK));
    EXPECT_EQ(b.getTotalMinutes(), 30u) << reads;
    uint16_t year = 0;
    uint8_t month = 0, day = 0;
    EXPECT_TRUE(b.getFinishDay(year, month, day)) << reads;
  }
}

// Power lost while the finished new file took the place of the old one.
TEST_F(StatsTest, CutOffHistoryReplaceKeepsTheNewHistory) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  const std::string file = historyFile(CUT_BOOK);
  std::filesystem::copy_file(file, testRoot() + "/before");
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 6, 5));
  std::filesystem::rename(file, file + ".tmp");
  std::filesystem::rename(testRoot() + "/before", file + ".bak");
  EXPECT_EQ(historyMinutes(CUT_BOOK), 35u);
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 7, 1));
  EXPECT_EQ(historyMinutes(CUT_BOOK), 36u);
  EXPECT_FALSE(std::filesystem::exists(file + ".bak"));
  EXPECT_FALSE(std::filesystem::exists(file + ".tmp"));
}

TEST_F(StatsTest, UnfinishedHistoryTempGivesThePreviousHistory) {
  ASSERT_TRUE(BookStats::addMinutes(CUT_BOOK, Y, M, 5, 30));
  const std::string file = historyFile(CUT_BOOK);
  std::filesystem::copy_file(file, file + ".tmp");
  std::filesystem::resize_file(file + ".tmp", std::filesystem::file_size(file) - 1);
  EXPECT_EQ(historyMinutes(CUT_BOOK), 30u) << "a leftover beside a good file is ignored";
  std::filesystem::rename(file, file + ".bak");
  EXPECT_EQ(historyMinutes(CUT_BOOK), 30u);
}

TEST_F(StatsTest, RecoveredHistoryFollowsAMove) {
  openTwiceAndRead("/books/a.epub");
  const std::string file = historyFile("/books/a.epub");
  std::filesystem::rename(file, file + ".tmp");
  ASSERT_TRUE(BookStats::movePath("/books/a.epub", "/read/a.epub"));
  EXPECT_EQ(historyMinutes("/read/a.epub"), 30u);
}

// Leftovers of a save name the same book: they are not a second book of that name.
TEST_F(StatsTest, SaveLeftoversAreNotAMovedBook) {
  openTwiceAndRead("/books/a.epub");
  const std::string file = historyFile("/books/a.epub");
  std::filesystem::copy_file(file, file + ".tmp");
  std::filesystem::copy_file(file, file + ".bak");
  ASSERT_TRUE(readSession("/moved/a.epub"));
  EXPECT_EQ(historyMinutes("/moved/a.epub"), 30u);
  // Moved back, the leftovers must not count as a history at the first path.
  ASSERT_TRUE(BookStats::addMinutes("/moved/a.epub", Y, M, 6, 5));
  ASSERT_TRUE(BookStats::movePath("/moved/a.epub", "/books/a.epub"));
  EXPECT_EQ(historyMinutes("/books/a.epub"), 35u);
}

TEST_F(StatsTest, SaveLeftoversDoNotReturnAfterAMoveByTheReader) {
  openTwiceAndRead("/books/a.epub");
  const std::string file = historyFile("/books/a.epub");
  std::filesystem::copy_file(file, file + ".tmp");
  std::filesystem::copy_file(file, file + ".bak");
  ASSERT_TRUE(BookStats::movePath("/books/a.epub", "/read/a.epub"));
  EXPECT_EQ(historyMinutes("/books/a.epub"), 0u);
  EXPECT_EQ(historyMinutes("/read/a.epub"), 30u);
}

// A power cut during the save, then the book was moved over USB.
TEST_F(StatsTest, ACutOffSaveFollowsABookMovedOutsideTheReader) {
  for (const char* left : {".tmp", ".bak", "both"}) {
    const std::string name = std::string("/") + left + ".epub";
    const std::string oldPath = "/books" + name;
    const std::string newPath = "/moved" + name;
    openTwiceAndRead(oldPath.c_str());
    const std::string file = historyFile(oldPath.c_str());
    if (std::string(left) == "both") {
      std::filesystem::copy_file(file, file + ".bak");
      std::filesystem::rename(file, file + ".tmp");
    } else {
      std::filesystem::rename(file, file + left);
    }
    ASSERT_TRUE(readSession(newPath.c_str())) << left;
    EXPECT_EQ(historyMinutes(newPath.c_str()), 30u) << left;
    for (const char* end : {"", ".tmp", ".bak"}) EXPECT_FALSE(std::filesystem::exists(file + end)) << left << end;
  }
}

// An unfinished first save holds nothing: it does not make the other book of that name a guess.
TEST_F(StatsTest, AnUnusableTempIsNotAMovedBook) {
  putBook("/one/a.epub");
  openTwiceAndRead("/one/a.epub");
  openTwiceAndRead("/two/a.epub");
  removeBook("/one/a.epub");
  const std::string file = historyFile("/two/a.epub");
  std::filesystem::rename(file, file + ".tmp");
  std::filesystem::resize_file(file + ".tmp", std::filesystem::file_size(file + ".tmp") - 1);
  ASSERT_TRUE(readSession("/moved/a.epub"));
  EXPECT_EQ(historyMinutes("/moved/a.epub"), 30u);
}

// Without a finished temp file the previous stats come back, not an empty history.
TEST_F(StatsTest, UnfinishedStatsTempGivesThePreviousStats) {
  auto& s = READING_STATS_STORE;
  s.addMinutes(Y, M, 1, 30);
  ASSERT_TRUE(s.saveToFile());
  const std::string bin = testRoot() + sdsystem::path("reading_stats.bin");
  std::filesystem::copy_file(bin, bin + ".tmp");
  std::filesystem::resize_file(bin + ".tmp", 8);
  std::filesystem::rename(bin, bin + ".bak");
  READING_STATS_STORE = ReadingStatsStore{};
  ASSERT_TRUE(s.loadFromFile());
  EXPECT_EQ(s.getTotalMinutes(), 30u);
}

TEST_F(StatsTest, BestDayIsTheDayWithTheMostMinutes) {
  auto& s = READING_STATS_STORE;
  EXPECT_EQ(s.getBestDay(nullptr).minutes, 0);
  s.addMinutes(2025, 12, 31, 50);
  s.addMinutes(Y, M, 3, 30);
  s.addMinutes(Y, M, 3, 40);  // the same day adds up to 70
  s.addMinutes(Y, M, 5, 70);  // a tie keeps the earlier day
  s.addMinutes(Y, M, 6, 20);
  const auto best = s.getBestDay(nullptr);
  EXPECT_EQ(best.year, Y);
  EXPECT_EQ(best.month, M);
  EXPECT_EQ(best.day, 3);
  EXPECT_EQ(best.minutes, 70);
}

TEST_F(StatsTest, BestDayPerLanguage) {
  auto& s = READING_STATS_STORE;
  s.addLanguageMinutes("ja-JP", 45, Y, M, 2);
  s.addLanguageMinutes("en", 90, Y, M, 3);
  s.addLanguageMinutes("ja", 20, Y, M, 4);
  const auto ja = s.getBestDay("ja");
  EXPECT_EQ(ja.day, 2);
  EXPECT_EQ(ja.minutes, 45);
  EXPECT_EQ(s.getBestDay("en").day, 3);
  EXPECT_EQ(s.getBestDay("de").minutes, 0);
}
