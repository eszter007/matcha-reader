#include <ArduinoJson.h>

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "stats/BookActivityParser.h"
#include "stats/BookListParser.h"
#include "stats/DailyStatsParser.h"
#include "stats/DevicePagesParser.h"
#include "stats/OverviewParser.h"
#include "stats/ProgressChangesParser.h"
#include "stats/StatsSync.h"
#include "util/RemoteProgress.h"

using statsSync::Day;

namespace {
int32_t day(const uint16_t y, const uint8_t m, const uint8_t d) { return statsSync::daysSince2000(y, m, d); }

void dates() {
  assert(day(2000, 1, 1) == 0);
  assert(day(2000, 3, 1) == 60);  // 2000 was a leap year
  assert(day(2026, 10, 24) == 9793);
  assert(day(2026, 3, 1) - day(2026, 2, 28) == 1);
}

void global() {
  const int32_t today = day(2026, 10, 24);
  // Read today, yesterday and three days ago (a Tuesday), plus one day outside the 730-day window.
  const std::vector<Day> days = {{today - 800, 60}, {today - 3, 600}, {today - 1, 1200}, {today, 300}};
  statsSync::Totals totals;
  totals.today = today;
  totals.seconds = 2160;
  totals.booksFinished = 4;
  totals.pages = 142177;
  totals.longestStreak = 2;
  totals.timeOfDay[0] = 1200;
  totals.timeOfDay[3] = 60;

  JsonDocument doc;
  statsSync::buildGlobal(doc, days, totals, 1, 2);
  assert(doc["anchor_day"] == today);
  assert(doc["seconds"] == 2160);
  assert(doc["completed"] == 4);
  assert(doc["pages"] == 142177);
  assert(doc["streak"] == 2);
  assert(doc["v"] == 5);

  // Only the requested slice goes into `daily`, as ISO dates.
  JsonArrayConst daily = doc["daily"].as<JsonArrayConst>();
  assert(daily.size() == 2);
  assert(std::string(daily[0]["date"].as<const char*>()) == "2026-10-21");
  assert(daily[0]["seconds"] == 600);
  assert(std::string(daily[1]["date"].as<const char*>()) == "2026-10-23");

  // Bit N = today - N, LSB first: today (bit 0), yesterday (bit 1), three days ago (bit 3).
  // The day outside the window sets nothing. 0b00001011 = 0x0B -> "Cw" in base64.
  const std::string history = doc["history_b64"].as<const char*>();
  assert(history.size() == 124);  // 92 bytes
  assert(history.rfind("CwAA", 0) == 0);
  assert(history.find_first_not_of('A', 4) == history.size() - 1);  // rest zero, then "="

  // 2026-10-24 is a Saturday; the server's weekdays run Monday first.
  JsonArrayConst dow = doc["dow"].as<JsonArrayConst>();
  assert(dow[5] == 300);   // Saturday
  assert(dow[4] == 1200);  // Friday
  assert(dow[2] == 600);   // Wednesday
  assert(dow[6] == 0);     // Sunday
  JsonArrayConst tod = doc["tod"].as<JsonArrayConst>();
  assert(tod.size() == 4);
  assert(tod[0] == 1200 && tod[1] == 0 && tod[2] == 0 && tod[3] == 60);
}

void book() {
  // 2026-10-01 is a Thursday, 2026-10-06 a Tuesday.
  const std::vector<BookDay> days = {{2026, 10, 1, 10}, {2026, 10, 6, 15}};
  JsonDocument doc;
  statsSync::addBook(doc, "0123456789abcdef0123456789abcdef", days, 3, 310, true);
  JsonObjectConst item = doc["items"][0];
  assert(item["seconds"] == 1500);
  assert(item["sessions"] == 3);
  assert(item["pages"] == 310);
  assert(item["completed"] == true);
  assert(item["start_date"] == 1790812800u);     // 2026-10-01 00:00 UTC
  assert(item["finished_date"] == 1791244800u);  // 2026-10-06, the last reading day
  assert(item["dow"][3] == 600);                 // Thursday
  assert(item["dow"][1] == 900);                 // Tuesday

  // A second book goes into the same body.
  statsSync::addBook(doc, "fedcba9876543210fedcba9876543210", days, 1, 0, false);
  assert(doc["items"].size() == 2);
  assert(doc["items"][0]["completed"] == true);
  assert(doc["items"][1]["document"] == "fedcba9876543210fedcba9876543210");
  assert(doc["items"][1]["finished_date"] == 0);

  // A stored finish day wins over the last reading day.
  const BookDay finishDay{2026, 10, 3, 0};
  statsSync::addBook(doc, "00112233445566778899aabbccddeeff", days, 1, 0, true, nullptr, 0, &finishDay);
  assert(doc["items"][2]["finished_date"] == 1790985600u);  // 2026-10-03
  assert(!doc["items"][0]["daily"].is<JsonArray>());        // no days asked for: none sent

  // Days go out as the server's {date, seconds}, only the slice asked for.
  JsonDocument withDays;
  statsSync::addBook(withDays, "0123456789abcdef0123456789abcdef", days, 3, 0, false, &days[1], 1);
  JsonArrayConst daily = withDays["items"][0]["daily"];
  assert(daily.size() == 1);
  assert(daily[0]["date"] == "2026-10-06");
  assert(daily[0]["seconds"] == 900);
  assert(withDays["items"][0]["seconds"] == 1500);  // totals still cover every day
}

// Only this reader's days come back, in the window, fed in small chunks the way TLS delivers them.
void download() {
  const std::string body =
      R"({"devices":[)"
      R"({"device_id":"kobo","device":"Kobo","stats":{"tod":[60,60,60,60],"daily":[{"date":"2026-10-20","seconds":600}]}},)"
      R"({"device_id":"crosspoint-reader","device":"CrossPoint","updated_at":1,)"
      R"("stats":{"v":5,"dow":[0,0,0,0,0,0,0],"tod":[6000,0,1200,59],"daily":[)"
      R"({"date":"2024-01-01","seconds":600},)"  // before the window
      R"({"date":"2026-10-23","seconds":2460},)"
      R"({"date":"2026-10-24","seconds":30},)"  // under a minute
      R"({"date":"bad","seconds":60},)"
      R"({"date":"2026-10-25","seconds":120}]}}],)"  // after today
      R"("bookorbit":{"daily":[{"date":"2026-10-22","seconds":600}]},"until":1761300100})";
  std::vector<DailyReading> days;
  days.reserve(4);
  DailyStatsParser parser(statsSync::DEVICE_ID, days, day(2026, 10, 24) - 729, day(2026, 10, 24));
  for (size_t i = 0; i < body.size(); i += 7) parser.feed(body.data() + i, std::min<size_t>(7, body.size() - i));
  assert(parser.complete());
  assert(parser.until() == 1761300100u);
  assert(days.size() == 1);
  assert(days[0].year == 2026 && days[0].month == 10 && days[0].day == 23 && days[0].minutesRead == 41);
  uint32_t tod[ReadingStatsStore::TIME_OF_DAY_BUCKETS];
  assert(parser.timeOfDayMinutes(tod));  // this reader's, in minutes; the Kobo's is not taken
  assert(tod[0] == 100 && tod[1] == 0 && tod[2] == 20 && tod[3] == 0);

  std::vector<DailyReading> cut;
  cut.reserve(1);
  DailyStatsParser truncated(statsSync::DEVICE_ID, cut, 0, day(2026, 10, 24));
  truncated.feed(body.data(), body.size() / 2);
  assert(!truncated.complete());
}

// The account digest and one per language group, in any chunking; groups past the capacity dropped.
void overview() {
  const std::string body =
      R"({"anchor_day":9793,"days":730,"history_b64":"CwAA","reading_days":53,"current_streak":2,)"
      R"("longest_streak":6,"books_finished":496,"finished_this_year":31,"pages_read":142177,"seconds":2880,)"
      R"("sessions":0,"today_seconds":420,"week_seconds":1500,"groups":{)"
      R"("ja":{"anchor_day":9793,"days":730,"history_b64":"Aw==","reading_days":3,"books_finished":1,)"
      R"("longest_streak":3,"seconds":1200,"week_seconds":600},)"
      R"("toolong":{"anchor_day":9793,"reading_days":9},)"
      R"("de":{"anchor_day":9793,"reading_days":1},"en":{"anchor_day":9793,"reading_days":2}}})";
  std::vector<StatsDigest> digests;
  digests.reserve(3);
  OverviewParser parser(digests);
  for (size_t i = 0; i < body.size(); i += 6) parser.feed(body.data() + i, std::min<size_t>(6, body.size() - i));
  assert(parser.complete());
  assert(digests.size() == 3);
  const StatsDigest& all = digests[0];
  assert(all.code[0] == '\0' && all.anchorDay == 9793 && all.days == 730);
  assert(all.history[0] == 0x0B && all.history[1] == 0);
  assert(all.readingDays == 53 && all.longestStreak == 6 && all.booksFinished == 496);
  assert(all.minutes == 48 && all.weekMinutes == 25);
  assert(std::string(digests[1].code) == "ja" && digests[1].history[0] == 0x03 && digests[1].minutes == 20);
  assert(digests[1].weekMinutes == 10 && digests[1].readingDays == 3);
  assert(std::string(digests[2].code) == "de" && digests[2].readingDays == 1);  // "en" did not fit

  std::vector<StatsDigest> cut;
  cut.reserve(1);
  OverviewParser truncated(cut);
  truncated.feed(body.data(), body.size() / 2);
  assert(!truncated.complete());
}

// A page of the book list arrives as begin/day/end calls, book by book, in any chunking.
void bookList() {
  const std::string body =
      R"({"items":[)"
      R"({"device_id":"crosspoint-reader","document":"a","title":"Kokoro","filename":"books/kokoro.epub","language":"ja",)"
      R"("updated_at":1,"stats":{"v":5,"sessions":4,"completed":true,"tod":[0,0,0,0],)"
      R"("daily":[{"date":"2026-10-23","seconds":900},{"date":"2026-10-24","seconds":30}]}},)"  // 30 s: under a minute
      R"({"device_id":"crosspoint-reader","document":"b","title":"No file","filename":null,"language":null,)"
      R"("stats":{"sessions":1,"completed":false,"daily":[{"date":"2026-10-24","seconds":600}]}},)"
      R"({"device_id":"crosspoint-reader","document":"c","filename":"old.epub","language":null,)"
      R"("stats":{"sessions":2,"completed":false}}],)"  // a server without per-book days
      R"("next":"cccccccccccccccccccccccccccccccccrosspoint-reader"})";
  struct Log {
    std::string calls;
  } log;
  const BookListParser::Sink sink{
      &log,
      [](void* c, const uint32_t hash, const bool finished, const uint32_t sessions, const char* language) {
        auto& l = static_cast<Log*>(c)->calls;
        l += "begin " + std::to_string(hash) + " " + std::to_string(finished) + " " + std::to_string(sessions) + " " +
             language + ";";
        return true;
      },
      [](void* c, const BookDay& d) {
        static_cast<Log*>(c)->calls +=
            "day " + std::to_string(d.month) + "-" + std::to_string(d.day) + " " + std::to_string(d.minutes) + ";";
        return true;
      },
      [](void* c) {
        static_cast<Log*>(c)->calls += "end;";
        return true;
      }};
  BookListParser parser(sink);
  for (size_t i = 0; i < body.size(); i += 5) parser.feed(body.data() + i, std::min<size_t>(5, body.size() - i));
  assert(parser.complete());
  assert(parser.books() == 2);
  assert(std::string(parser.next()) == "cccccccccccccccccccccccccccccccccrosspoint-reader");
  const std::string kokoro = std::to_string(bookNameHash("kokoro.epub", 11));
  const std::string old = std::to_string(bookNameHash("old.epub", 8));
  assert(log.calls == "begin " + kokoro + " 1 4 ja;day 10-23 15;end;begin " + old + " 0 2 ;end;");

  BookListParser last(sink);
  const std::string lastPage = R"({"items":[],"next":null,"until":1761300100})";
  last.feed(lastPage.data(), lastPage.size());
  assert(last.complete() && last.next()[0] == '\0');
  assert(last.until() == 1761300100u);
  assert(parser.until() == 0);  // a server without it
}
// The server's per-book activity, recorded from crosspoint-sync for a book a position-only reader opened in
// May and this reader read in October: every reading day (a sync with no time counts), the start and finish,
// and the requested hash it answers -- which comes last, so the book is only passed at its end.
void bookActivity() {
  const std::string body =
      R"({"books":[{"document":"7c1d785169444f0dde4828055d3e3d58","started_at":1779616800,"last_at":1782900000,)"
      R"("percentage":0.2,"finished_at":1793703600,"completed":true,"page_count":null,"pages_read":null,)"
      R"("days_to_finish":164,"start_manual":false,"finish_manual":false,)"
      R"("reading_days":["2026-05-24","2026-07-01","2026-10-23","2026-10-24","2026-11-03"],"days":[)"
      R"({"day":"2026-05-24","syncs":1,"pages":0,"seconds":0,"from":0.02,"to":0.02},)"
      R"({"day":"2026-07-01","syncs":1,"pages":0,"seconds":0,"from":0.02,"to":0.2},)"
      R"({"day":"2026-09-30","started":true,"syncs":0,"pages":0,"seconds":0,"from":0,"to":0},)"  // a chosen start only
      R"({"day":"2026-10-23","syncs":0,"pages":0,"seconds":180,"from":0,"to":0},)"
      R"({"day":"2026-10-24","syncs":0,"pages":0,"seconds":480,"from":0,"to":0},)"
      R"({"day":"2026-11-03","syncs":0,"pages":0,"seconds":2700,"from":0.2,"to":0.2}],)"
      R"("requested":["7c1d785169444f0dde4828055d3e3d58","not-a-hash"]},)"
      R"({"document":"0123456789abcdef0123456789abcdef","started_at":0,"finished_at":null,"days":[],)"
      R"("requested":[]}]})";  // no usable key: skipped
  struct Log {
    std::string calls;
  } log;
  const BookActivityParser::Sink sink{&log, [](void* c, const uint32_t* keys, const size_t n, const int64_t started,
                                               const int64_t finished, const BookDay* days, const size_t count) {
                                        auto& l = static_cast<Log*>(c)->calls;
                                        for (size_t i = 0; i < n; i++) l += std::to_string(keys[i]) + " ";
                                        l += std::to_string(started) + " " + std::to_string(finished) + ":";
                                        for (size_t i = 0; i < count; i++) {
                                          l += " " + std::to_string(days[i].month) + "-" + std::to_string(days[i].day) +
                                               "/" + std::to_string(days[i].minutes);
                                        }
                                        l += ";";
                                        return true;
                                      }};
  BookActivityParser parser(sink);
  for (size_t i = 0; i < body.size(); i += 7) parser.feed(body.data() + i, std::min<size_t>(7, body.size() - i));
  assert(parser.complete());
  assert(parser.books() == 1);
  assert(log.calls == "2082306129 1779616800 1793703600: 5-24/0 7-1/0 10-23/3 10-24/8 11-3/45;");
}

// A page of the progress feed: each document's keys (hash, then aliases) and its percentage, in any chunking.
void progressChanges() {
  const std::string body =
      R"({"cursor":4812,"more":true,"changes":[)"
      R"({"document":"a1b2c3d4e5f60718293a4b5c6d7e8f90","aliases":["ffeeddccbbaa99887766554433221100"],)"
      R"("percentage":1,"progress":"/body/DocFragment[12]","position":{"spine":3,"page":[1,2]},"device":"Phone",)"
      R"("device_id":"phone","timestamp":1791234567},)"
      R"({"document":"0123456789abcdef0123456789abcdef","aliases":[],"percentage":0.4213,"position":null},)"
      R"({"document":"not-a-hash","percentage":1},)"                             // no usable key: skipped
      R"({"document":"99999999aaaaaaaabbbbbbbbcccccccc","percentage":null}]})";  // no percentage: skipped
  struct Log {
    std::string calls;
  } log;
  const ProgressChangesParser::Sink sink{&log, [](void* c, const uint32_t* keys, const size_t n, const float pct) {
                                           auto& l = static_cast<Log*>(c)->calls;
                                           for (size_t i = 0; i < n; i++) l += std::to_string(keys[i]) + " ";
                                           l += std::to_string(static_cast<int>(pct * 100 + 0.5f)) + ";";
                                           return true;
                                         }};
  ProgressChangesParser parser(sink);
  for (size_t i = 0; i < body.size(); i += 3) parser.feed(body.data() + i, std::min<size_t>(3, body.size() - i));
  assert(parser.complete());
  assert(parser.cursor() == 4812 && parser.more() && parser.changes() == 2);
  assert(log.calls == std::to_string(0xa1b2c3d4u) + " " + std::to_string(0xffeeddccu) + " 100;" +
                          std::to_string(0x01234567u) + " 42;");

  // A sink that refuses a change, or a page cut short, does not count as read.
  const ProgressChangesParser::Sink full{nullptr, [](void*, const uint32_t*, size_t, float) { return false; }};
  ProgressChangesParser refused(full);
  refused.feed(body.data(), body.size());
  assert(!refused.complete());
  ProgressChangesParser cut(sink);
  cut.feed(body.data(), body.size() / 2);
  assert(!cut.complete());

  // Badge percents: finished from 98% on, as the server counts it; never 100 below that.
  assert(remoteProgress::percentOf(1.0f) == 100 && remoteProgress::percentOf(0.98f) == 100);
  assert(remoteProgress::percentOf(0.979f) == 97 && remoteProgress::percentOf(0.5f) == 50);
  assert(remoteProgress::percentOf(0.0f) == 0 && remoteProgress::percentOf(-1.0f) == 0);

  const std::string last = R"({"cursor":4900,"more":false,"changes":[]})";
  ProgressChangesParser end(sink);
  end.feed(last.data(), last.size());
  assert(end.complete() && end.cursor() == 4900 && !end.more() && end.changes() == 0);
}

uint32_t pagesIn(const std::string& body, const char* document, bool& complete) {
  DevicePagesParser parser(statsSync::DEVICE_ID, document);
  for (size_t i = 0; i < body.size(); i += 5) parser.feed(body.data() + i, std::min<size_t>(5, body.size() - i));
  complete = parser.complete();
  return parser.pages();
}

// The server's page count for this account's readers, among other devices and merged copies.
void devicePages() {
  bool complete = false;
  const std::string global =
      R"({"devices":[{"device_id":"crosspoint-reader","device":"CrossPoint","updated_at":1,)"
      R"("stats":{"v":5,"sessions":0,"seconds":9,"pages":9120,"tod":[1,2,3,4],"daily":[{"date":"2026-10-23","seconds":7}]}},)"
      R"({"device_id":"kobo","device":"Kobo","stats":{"pages":77}}],"bookorbit":{"pages":5},"until":1761300100})";
  assert(pagesIn(global, nullptr, complete) == 9120 && complete);
  assert(pagesIn(global.substr(0, global.size() - 1), nullptr, complete) == 9120 && !complete);
  assert(pagesIn(R"({"devices":[],"until":1})", nullptr, complete) == 0 && complete);

  constexpr char A[] = "0123456789abcdef0123456789abcdef";
  constexpr char B[] = "fedcba9876543210fedcba9876543210";
  const std::string book =
      R"({"document":"0123456789abcdef0123456789abcdef","combined":{"pages":999,"daily":[]},"bookorbit":null,)"
      R"("devices":[{"device_id":"kobo","document":"0123456789abcdef0123456789abcdef","stats":{"pages":11}},)"
      R"({"device_id":"crosspoint-reader","document":"fedcba9876543210fedcba9876543210","stats":{"pages":22,"completed":true}},)"
      R"({"device_id":"crosspoint-reader","document":"0123456789abcdef0123456789abcdef","stats":{"pages":33,"daily":[]}}]})";
  assert(pagesIn(book, A, complete) == 33 && complete);
  assert(pagesIn(book, B, complete) == 22 && complete);
  assert(pagesIn(book, "00000000000000000000000000000000", complete) == 0 && complete);
}
}  // namespace

int main() {
  dates();
  global();
  book();
  download();
  overview();
  bookList();
  progressChanges();
  bookActivity();
  devicePages();
  puts("stats sync tests passed");
  return 0;
}
