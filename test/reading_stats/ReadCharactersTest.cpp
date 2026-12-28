#include <gtest/gtest.h>

#include "activities/reader/ReadCharacters.h"
#include "stats/CharsRead.h"

namespace {
// A file of 10,000 visible characters, 8,000 of them counted.
TextPosition at(const int file, const int64_t offset, const bool laidOut = true) {
  return {file, offset, laidOut ? 10000u : 0u, laidOut ? 8000u : 0u};
}

struct Reader {
  ReadCharacters counter;
  PendingReading read;
  uint32_t ms = 1000;

  void show(const TextPosition& page, const uint32_t turned, const uint32_t afterSeconds = 60) {
    ms += afterSeconds * 1000;
    counter.pageShown(ms, page, turned, read);
  }
  void expect(const uint32_t chars, const uint32_t seconds) const {
    EXPECT_EQ(read.chars.load(), chars);
    EXPECT_EQ(read.charSeconds.load(), seconds);
  }
};
}  // namespace

TEST(ReadCharacters, CountsPagesTurnedForward) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 500), 1, 60);
  r.show(at(0, 1000), 1, 30);
  r.expect(800, 90);
}

TEST(ReadCharacters, SkimmedAndAbandonedPagesDoNotCount) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 500), 1, 1);
  r.show(at(0, 1000), 1, 31 * 60);
  r.expect(0, 0);
  r.show(at(0, 1500), 1, 20 * 60);  // time beyond 10 minutes is a break
  r.expect(400, 600);
}

TEST(ReadCharacters, JumpsAndTurnsBackDoNotCount) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 5000), 0);  // a jump
  r.show(at(0, 4500), 0);  // back
  r.expect(0, 0);
}

TEST(ReadCharacters, ARereadPageCountsOnce) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 500), 1);
  r.show(at(0, 0), 0);  // back
  r.show(at(0, 500), 1);
  r.show(at(0, 1000), 1);
  r.expect(800, 120);
}

// Text jumped over is still unread after a look ahead.
TEST(ReadCharacters, AJumpAheadLeavesTheSkippedTextToCount) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 9000), 0);
  r.show(at(0, 0), 0);
  r.show(at(0, 500), 1);
  r.expect(400, 60);
}

// The page redrawn after a lookup or a menu keeps its time.
TEST(ReadCharacters, ARedrawKeepsThePagesTime) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 0), 0, 40);
  r.show(at(0, 500), 1, 20);
  r.expect(400, 60);
}

TEST(ReadCharacters, TheLastPageOfAFileCountsToItsEnd) {
  Reader r;
  r.show(at(0, 9500), 0);
  r.show(at(1, 0), 1);
  r.expect(400, 60);
  r.show(at(1, 500), 1);
  r.expect(800, 120);
}

TEST(ReadCharacters, TheEndOfTheBookCountsTheLastPage) {
  Reader r;
  r.show(at(3, 9500), 0);
  r.show(TextPosition{4}, 1);
  r.expect(400, 60);
  r.show(TextPosition{4}, 0);
  r.expect(400, 60);
}

// The totals come once the file is laid out; pages read before that are added then.
TEST(ReadCharacters, PagesReadDuringLayoutAreAddedLater) {
  Reader r;
  r.show(at(0, 0, false), 0);
  r.show(at(0, 500, false), 1);
  r.expect(0, 0);
  r.show(at(0, 1000), 1);
  r.expect(800, 120);
}

// A file left before it is laid out: the last known share of furigana and spaces, else everything counts.
TEST(ReadCharacters, AFileNeverLaidOutStillCounts) {
  Reader r;
  r.show(at(0, 0, false), 0);
  r.show(at(0, 500, false), 1);
  r.counter.settle(r.read);  // the book is closed
  r.expect(500, 60);
  r.show(at(1, 0), 0);
  r.show(at(2, 0, false), 0);
  r.show(at(2, 500, false), 1);
  r.expect(500, 60);
  r.show(at(3, 0, false), 0);
  r.expect(900, 120);
}

TEST(ReadCharacters, TheSkippedPartCountsAfterReadingAhead) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 9000), 0);
  r.show(at(0, 9500), 1);
  r.show(at(0, 0), 0);
  r.show(at(0, 500), 1);
  r.expect(800, 120);
}

TEST(ReadCharacters, ARereadAcrossAChapterEndCountsOnce) {
  Reader r;
  r.show(at(0, 9500), 0);
  r.show(at(1, 0), 1);
  r.show(at(0, 9500), 0);  // back
  r.show(at(1, 0), 1);
  r.show(at(1, 500), 1);
  r.expect(800, 120);
}

TEST(ReadCharacters, TurnsMadeDuringADrawCountOnePage) {
  Reader r;
  r.show(at(0, 0), 0);
  r.show(at(0, 2000), 4);
  r.expect(400, 60);
}

TEST(ReadCharacters, BooksWithoutTextCountNothing) {
  Reader r;
  r.show(TextPosition{}, 0);
  r.show(TextPosition{}, 1);
  r.expect(0, 0);
}

// A manga page: its text counts when it is turned, with the time on all of its panels.
TEST(ReadCharacters, AMangaPageCountsAsAWhole) {
  const auto page = [](const int number, const uint32_t chars) { return TextPosition{number, 0, chars, chars, true}; };
  Reader r;
  r.show(page(0, 80), 0);
  r.show(page(0, 80), 1, 20);  // the first panel
  r.show(page(0, 80), 1, 1);
  r.expect(0, 0);
  r.show(page(1, 0), 2, 9);  // the last panel and the page, turned during one draw
  r.expect(80, 30);
  r.show(page(2, 50), 1);  // a page without text
  r.expect(80, 30);
  r.show(page(1, 0), 0);  // back
  r.show(page(2, 50), 1);
  r.show(TextPosition{3}, 1, 10);
  r.expect(130, 40);
}

TEST(ReadCharacters, MangaPagesReadAgainCountOnce) {
  Reader r;
  const auto show = [&r](const int number, const uint32_t turned) {
    r.show(TextPosition{number, 0, 10, 10, true}, turned);
  };
  show(0, 0);
  for (int i = 1; i <= 5; i++) show(i, 1);
  r.expect(50, 300);
  for (int i = 4; i >= 1; i--) show(i, 0);
  for (int i = 2; i <= 6; i++) show(i, 1);
  r.expect(60, 360);
}

TEST(ReadCharacters, SpeedAndDigits) {
  EXPECT_EQ((CharsRead{1000, 299}.perHour()), 0u) << "too little to measure";
  EXPECT_EQ((CharsRead{115150, 28200}.perHour()), 14700u);
  EXPECT_EQ((CharsRead{4000000000u, 4000000}.perHour()), 3600000u) << "no overflow";
  char out[16];
  const auto text = [&out](const uint32_t v) {
    CharsRead::format(out, sizeof(out), v);
    return std::string(out);
  };
  EXPECT_EQ(text(0), "0");
  EXPECT_EQ(text(999), "999");
  EXPECT_EQ(text(14007), "14 007");
  EXPECT_EQ(text(1000050), "1 000 050");
}
