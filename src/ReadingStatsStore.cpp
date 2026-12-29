#include "ReadingStatsStore.h"

#include <Arduino.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SdSystemDir.h>
#include <StagedFile.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <numeric>

#include "BookStatsDownload.h"
#include "stats/StatsRecords.h"
#include "util/CjkScript.h"

ReadingStatsStore ReadingStatsStore::instance;

static std::string statsPath() { return sdsystem::path("reading_stats.bin"); }
static std::string statsTempPath() { return statsPath() + ".tmp"; }
// Changes recorded since the last compact(); see record().
static std::string journalPath() { return sdsystem::path("reading_stats.log"); }
// Server minutes waiting for mergeDownload(): a uint16_t count, then DailyReading records.
static std::string downloadPath() { return sdsystem::path("reading_stats_download.bin"); }
// The sync account's overview: a version byte, a count, the account key, then StatsDigest records.
static std::string accountPath() { return sdsystem::path("reading_stats_account.bin"); }
static constexpr uint8_t ACCOUNT_VERSION = 2;
static constexpr uint8_t MAX_DIGESTS = 21;  // all languages plus the server's 20 groups
// Journal records start with this byte, so a torn or foreign tail is recognised and ignored.
static constexpr uint8_t JOURNAL_RECORD_MAGIC = 0xA5;
// Leads the language field of a record that carries only the time of day of the minutes before it: the bucket,
// then the minutes as two bytes. Its minutes are 0 and its paths empty, so a reader that does not know it skips it.
static constexpr char TIME_OF_DAY_MARK = '\x02';
// The same for a record that carries only page turns, as four bytes. It names the book when no minutes were
// recorded with them, so that the book's day still moves.
static constexpr char PAGES_MARK = '\x03';
// The same for characters read: the language's charLanguageIndex(), then characters and seconds, four bytes each.
static constexpr char CHARS_MARK = '\x04';
static constexpr uint16_t CHARS_FIELD_BYTES = 10;
// A journal opens with this byte and a random nonce, so no two journals share a prefix: the fold
// marker (see compact()) recognises a journal by its leading bytes.
static constexpr uint8_t JOURNAL_HEADER_MAGIC = 0x5A;
static constexpr size_t JOURNAL_HEADER_BYTES = 5;
static constexpr size_t MAX_STORED_PATH = 500;
// Leads a journal record's finished path that comes off the finished list (Change::unfinished). Never the
// first byte of a path.
static constexpr char UNFINISHED_MARK = '\x01';
// record() runs on the main loop, the end-of-book summary on the render task; one journal writer
// at a time, and no fold while a record is being appended. Recursive: compact() and the summary's
// table path hold it while recoverInterruptedSave() takes it again.
static std::recursive_mutex& journalMutex() {
  static std::recursive_mutex m;
  return m;
}
// Heap a table reserve must leave behind; a reserve() that cannot be served aborts.
static constexpr uint32_t TABLE_RESERVE_MARGIN = 4 * 1024;
static bool tableFits(const size_t bytes) { return HalMemory::largestBlockFor(bytes) >= bytes + TABLE_RESERVE_MARGIN; }
// v3 appends the per-book block after the finished-book paths; v4 appends the per-day-per-language
// block after that. Each older reader stops where its own format ends and ignores what follows,
// rather than rejecting the file -- it will, however, drop the newer blocks the next time it saves. v5 appends
// the time-of-day totals after the fold marker, v6 the page turns after those, v7 the characters read.
static constexpr uint8_t STATS_VERSION = 7;
// A byte no stats format could carry: 0, or a version far past any written so far. Such a file is
// not read, folded or rewritten -- one filled with text (cross-linked clusters; '{' is 123) would
// otherwise parse as stats. A newer real format still reads, as above.
static constexpr uint8_t MAX_PLAUSIBLE_STATS_VERSION = 31;
static bool plausibleStatsVersion(const uint8_t version) {
  return version >= 1 && version <= MAX_PLAUSIBLE_STATS_VERSION;
}
// Longest language tag a per-book entry stores, on disk and in memory. Enforced on BOTH sides:
// the writer clamps to it, and the loader rejects anything longer rather than allocating on a
// corrupt or misaligned file's say-so.
static constexpr size_t MAX_STORED_LANGUAGE = 15;

namespace {
int daysSinceEpoch(uint16_t y, uint8_t m, uint8_t d) {
  int yy = y, mm = m;
  if (mm <= 2) {
    yy--;
    mm += 12;
  }
  return 365 * yy + yy / 4 - yy / 100 + yy / 400 + (153 * (mm - 3) + 2) / 5 + d - 306;
}

int dowFromDate(uint16_t y, uint8_t m, uint8_t d) {
  return daysSinceEpoch(y, m, d) % 7;  // 0=Sun
}

void subtractDays(uint16_t& y, uint8_t& m, uint8_t& d, int n) {
  // Exact Gregorian inverse of daysSinceEpoch (Howard Hinnant's civil_from_days, shifted so
  // day 0 = 0000-03-01). The previous version estimated the year with the Julian 1461-day
  // cycle, which by the 2020s runs ~15 days late -- dates in the first half of March resolved
  // into the previous March-based year and came back 1-2 days off, corrupting streaks and
  // week/month views that cross early March.
  const int z = daysSinceEpoch(y, m, d) - n + 305;                             // days since 0000-03-01
  const int era = (z >= 0 ? z : z - 146096) / 146097;                          // 400-year eras
  const unsigned doe = static_cast<unsigned>(z - era * 146097);                // [0, 146096]
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  // [0, 399]
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);                // [0, 365]
  const unsigned mp = (5 * doy + 2) / 153;                                     // [0, 11], 0 = March
  d = static_cast<uint8_t>(doy - (153 * mp + 2) / 5 + 1);
  m = static_cast<uint8_t>(mp < 10 ? mp + 3 : mp - 9);
  y = static_cast<uint16_t>(static_cast<int>(yoe) + era * 400 + (m <= 2 ? 1 : 0));
}

// "ja-JP" / "JA" / "ja_jp" all bucket as "ja". Anything longer than 3 chars (no ISO-639 code is)
// is truncated rather than rejected, so a malformed tag still lands in a stable bucket.
void normalizeLanguage(const char* in, char out[4]) {
  size_t n = 0;
  for (const char* p = in; p && *p; p++) {
    const char c = *p;
    if (c == '-' || c == '_' || n == 3) break;
    out[n++] = static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
  }
  for (; n < 4; n++) out[n] = '\0';

  // Country codes people reach for instead of the language code. Left unmapped they would each
  // open a second bucket for a language that already has one, splitting its totals in half.
  static constexpr struct {
    const char* from;
    const char* to;
  } ALIASES[] = {{"jp", "ja"}, {"cn", "zh"}, {"kr", "ko"}};
  const auto* alias =
      std::find_if(std::begin(ALIASES), std::end(ALIASES), [&out](const auto& a) { return strcmp(out, a.from) == 0; });
  if (alias != std::end(ALIASES)) strncpy(out, alias->to, 4);
}

using statsrecords::daysInMonth;
}  // namespace

int ReadingStatsStore::charLanguageIndex(const char* language) {
  char code[4];
  normalizeLanguage(language, code);
  if (cjk::isCantoneseTag(code)) return 2;
  const CjkScript script = cjk::scriptForLanguage(code);
  return script == CjkScript::Japanese ? 0 : cjk::isChinese(script) ? 1 : -1;
}

CharsRead ReadingStatsStore::getCharsRead(const char* language) const {
  CharsRead sum;
  const int only = language ? charLanguageIndex(language) : -1;
  if (language && only < 0) return sum;
  for (size_t i = 0; i < CHAR_LANGUAGE_COUNT; i++) {
    if (only < 0 || only == static_cast<int>(i)) sum.add(charsRead[i]);
  }
  return sum;
}

void ReadingStatsStore::addMinutes(uint16_t year, uint8_t month, uint8_t day, uint16_t minutes) {
  const int epoch = daysSinceEpoch(year, month, day);
  // From the back: the day added is almost always the newest, so this ends in a step or two.
  for (auto it = days.rbegin(); it != days.rend(); ++it) {
    const int e = daysSinceEpoch(it->year, it->month, it->day);
    if (e == epoch) {
      // Saturating: a wrap would display a small plausible number instead of an obvious fault.
      const uint32_t sum = static_cast<uint32_t>(it->minutesRead) + minutes;
      it->minutesRead = static_cast<uint16_t>(sum > UINT16_MAX ? UINT16_MAX : sum);
      return;
    }
    if (e < epoch) {
      // Sorted insert. Only a backwards clock jump lands anywhere but the end; the streak
      // passes depend on the ordering.
      days.insert(it.base(), {year, month, day, minutes});
      return;
    }
  }
  days.insert(days.begin(), {year, month, day, minutes});
}

// A book the server knows as finished but this card has never finished: counted under this stand-in
// until the book itself is marked finished here. Never a real path, so isFinished() never matches it.
static std::string remoteFinishedPath(const uint32_t nameHash) {
  char buf[20];
  snprintf(buf, sizeof(buf), "remote:%08lx", static_cast<unsigned long>(nameHash));
  return buf;
}

int32_t ReadingStatsStore::dayNumber(const uint16_t year, const uint8_t month, const uint8_t day) {
  return daysSinceEpoch(year, month, day);
}

void ReadingStatsStore::mergeMinutes(const uint16_t year, const uint8_t month, const uint8_t day,
                                     const uint16_t minutes) {
  const uint16_t have = getMinutesForDay(year, month, day);
  if (minutes > have) addMinutes(year, month, day, minutes - have);
}

void ReadingStatsStore::mergeLanguageMinutes(const char* language, const uint16_t minutes, const uint16_t year,
                                             const uint8_t month, const uint8_t day) {
  char lang[4];
  normalizeLanguage(language, lang);
  const int epoch = daysSinceEpoch(year, month, day);
  const auto dateOf = [](const LanguageDaily& e) { return daysSinceEpoch(e.year, e.month, e.day); };
  // Sorted by date, so a binary search: a downloaded history merges thousands of days at boot.
  auto it = std::lower_bound(languageDays.begin(), languageDays.end(), epoch,
                             [&dateOf](const LanguageDaily& e, const int d) { return dateOf(e) < d; });
  uint16_t have = 0;
  for (; it != languageDays.end() && dateOf(*it) == epoch; ++it) {
    if (memcmp(it->language, lang, sizeof(lang)) == 0) {
      have = it->minutesRead;
      break;
    }
  }
  if (minutes > have) addLanguageMinutes(language, minutes - have, year, month, day);
}

void ReadingStatsStore::addBookMinutes(const char* bookPath, const char* language, const uint16_t minutes,
                                       const uint16_t year, const uint8_t month, const uint8_t day) {
  if (!bookPath || !*bookPath) return;
  const int32_t today = daysSinceEpoch(year, month, day);
  // Clamped to the small-string-optimisation limit: real tags ("ja", "zh-Hant") fit easily, and
  // this keeps each entry's language free of a heap allocation and its on-disk length in a byte.
  // MAX_STORED_LANGUAGE is the same bound the loader enforces on a language read back from disk.
  const std::string lang(language ? language : "", language ? strnlen(language, MAX_STORED_LANGUAGE) : 0);

  for (auto& b : books) {
    if (b.path != bookPath) continue;
    b.minutesRead += minutes;
    b.lastReadDay = today;
    if (!lang.empty()) b.language = lang;
    return;
  }

  if (books.size() >= MAX_BOOKS) {
    auto oldest = std::min_element(books.begin(), books.end(), [](const BookReading& a, const BookReading& b) {
      return a.lastReadDay < b.lastReadDay;
    });
    books.erase(oldest);
  }
  // Deliberately not reserve(MAX_BOOKS): that would commit ~11KB of DRAM the moment the first
  // book is read. This grows one entry per new book, not in a loop.
  books.push_back({bookPath, lang, minutes, today});
}

void ReadingStatsStore::adjustBookDay(const char* bookPath, const uint16_t year, const uint8_t month, const uint8_t day,
                                      const int32_t delta) {
  if (!bookPath || !*bookPath || delta == 0) return;
  BookReading* book = nullptr;
  for (auto& b : books) {
    if (b.path == bookPath) book = &b;
  }
  const char* language = book ? book->language.c_str() : "";
  if (delta > 0) {
    const auto add = static_cast<uint16_t>(delta > UINT16_MAX ? UINT16_MAX : delta);
    addMinutes(year, month, day, add);
    addLanguageMinutes(language, add, year, month, day);
    if (book) book->minutesRead += add;
    return;
  }
  const auto take = static_cast<uint32_t>(-delta);
  const int epoch = daysSinceEpoch(year, month, day);
  for (auto it = days.begin(); it != days.end(); ++it) {
    if (daysSinceEpoch(it->year, it->month, it->day) != epoch) continue;
    it->minutesRead = static_cast<uint16_t>(it->minutesRead > take ? it->minutesRead - take : 0);
    if (it->minutesRead == 0) days.erase(it);
    break;
  }
  char lang[4];
  normalizeLanguage(language, lang);
  for (auto it = languageDays.begin(); it != languageDays.end(); ++it) {
    if (daysSinceEpoch(it->year, it->month, it->day) != epoch || memcmp(it->language, lang, sizeof(lang)) != 0) {
      continue;
    }
    it->minutesRead = static_cast<uint16_t>(it->minutesRead > take ? it->minutesRead - take : 0);
    if (it->minutesRead == 0) languageDays.erase(it);
    break;
  }
  if (book) book->minutesRead = book->minutesRead > take ? book->minutesRead - take : 0;
}

void ReadingStatsStore::addLanguageMinutes(const char* language, const uint16_t minutes, const uint16_t year,
                                           const uint8_t month, const uint8_t day) {
  char lang[4];
  normalizeLanguage(language, lang);

  const int epoch = daysSinceEpoch(year, month, day);
  LanguageDaily fresh{year, month, day, {}, minutes};
  memcpy(fresh.language, lang, sizeof(lang));

  // Sorted like days, so the per-language streak passes need no scratch buffer. From the back:
  // the date added is almost always the newest.
  const auto dateOf = [](const LanguageDaily& e) { return daysSinceEpoch(e.year, e.month, e.day); };
  auto pos = languageDays.end();
  while (pos != languageDays.begin() && dateOf(*(pos - 1)) > epoch) --pos;
  // The whole run of this date, not just its last entry: reading ja, en, then ja again in one day
  // must add to the first ja record, not open a second one.
  for (auto it = pos; it != languageDays.begin() && dateOf(*(it - 1)) == epoch; --it) {
    auto& e = *(it - 1);
    if (memcmp(e.language, lang, sizeof(lang)) == 0) {
      const uint32_t sum = static_cast<uint32_t>(e.minutesRead) + minutes;
      e.minutesRead = static_cast<uint16_t>(sum > UINT16_MAX ? UINT16_MAX : sum);
      return;
    }
  }
  languageDays.insert(pos, fresh);
}

uint16_t ReadingStatsStore::getMinutesForDay(const char* language, const uint16_t year, const uint8_t month,
                                             const uint8_t day) const {
  char lang[4];
  normalizeLanguage(language, lang);
  const auto it = std::find_if(languageDays.begin(), languageDays.end(), [&](const LanguageDaily& e) {
    return e.year == year && e.month == month && e.day == day && memcmp(e.language, lang, sizeof(lang)) == 0;
  });
  return it == languageDays.end() ? 0 : it->minutesRead;
}

uint32_t ReadingStatsStore::getTotalMinutes(const char* language) const {
  const auto* g = accountFor(language);
  return g ? accountMinutes(language, *g) : localMinutes(language);
}

void ReadingStatsStore::getLanguages(std::vector<LanguageSummary>& out) const {
  out.clear();
  for (const auto& e : languageDays) {
    auto it = std::find_if(out.begin(), out.end(),
                           [&e](const LanguageSummary& s) { return memcmp(s.code, e.language, sizeof(s.code)) == 0; });
    if (it != out.end()) {
      it->minutes += e.minutesRead;
      continue;
    }
    LanguageSummary s{};
    memcpy(s.code, e.language, sizeof(s.code));
    s.minutes = e.minutesRead;
    out.push_back(s);
  }
  // Languages read on other devices get a tab too, and every tab sorts by the account's minutes.
  for (size_t i = 1; i < account.size(); i++) {
    const auto it = std::find_if(out.begin(), out.end(), [&](const LanguageSummary& s) {
      return memcmp(s.code, account[i].code, sizeof(s.code)) == 0;
    });
    if (it != out.end()) continue;
    LanguageSummary s{};
    memcpy(s.code, account[i].code, sizeof(s.code));
    out.push_back(s);
  }
  if (!account.empty()) {
    for (auto& s : out) {
      if (s.code[0]) s.minutes = getTotalMinutes(s.code);
    }
  }
  // Most-read first, so the wanted tab is the one you land on.
  std::sort(out.begin(), out.end(),
            [](const LanguageSummary& a, const LanguageSummary& b) { return a.minutes > b.minutes; });
}

int ReadingStatsStore::getStreak(const char* language, const uint16_t todayYear, const uint8_t todayMonth,
                                 const uint8_t todayDay) const {
  if (const auto* g = accountFor(language)) return accountStreak(language, *g, todayYear, todayMonth, todayDay);
  char lang[4];
  normalizeLanguage(language, lang);
  int expected = daysSinceEpoch(todayYear, todayMonth, todayDay);
  // Until today is read the streak runs to yesterday, as accountStreak() counts it.
  if (getMinutesForDay(language, todayYear, todayMonth, todayDay) == 0) expected--;
  int streak = 0;
  for (auto it = languageDays.rbegin(); it != languageDays.rend(); ++it) {
    if (memcmp(it->language, lang, sizeof(lang)) != 0 || it->minutesRead == 0) continue;
    const int e = daysSinceEpoch(it->year, it->month, it->day);
    if (e > expected) continue;
    if (e != expected) break;
    streak++;
    expected--;
  }
  return streak;
}

int ReadingStatsStore::getLongestStreak(const char* language) const {
  char lang[4];
  normalizeLanguage(language, lang);
  int maxStreak = 0, cur = 0, prev = 0;
  for (const auto& e : languageDays) {
    if (memcmp(e.language, lang, sizeof(lang)) != 0 || e.minutesRead == 0) continue;
    const int ep = daysSinceEpoch(e.year, e.month, e.day);
    if (cur == 0) {
      cur = 1;
    } else if (ep == prev + 1) {
      cur++;
    } else if (ep != prev) {
      cur = 1;
    }
    prev = ep;
    if (cur > maxStreak) maxStreak = cur;
  }
  // The server's run counts every device; a current run can have outgrown it since it answered.
  const auto* g = accountFor(language);
  return g ? std::max<int>({maxStreak, g->longestStreak, accountRecentRun(language, *g)}) : maxStreak;
}

int ReadingStatsStore::getDaysRead(const char* language) const {
  if (const auto* g = accountFor(language)) return accountDaysRead(language, *g);
  char lang[4];
  normalizeLanguage(language, lang);
  return static_cast<int>(std::count_if(languageDays.begin(), languageDays.end(), [&lang](const LanguageDaily& e) {
    return memcmp(e.language, lang, sizeof(lang)) == 0 && e.minutesRead > 0;
  }));
}

uint16_t ReadingStatsStore::getMinutesThisWeek(const char* language, const uint16_t todayYear, const uint8_t todayMonth,
                                               const uint8_t todayDay) const {
  if (const auto* g = accountFor(language)) return accountWeekMinutes(language, *g, todayYear, todayMonth, todayDay);
  return localWeekMinutes(language, todayYear, todayMonth, todayDay);
}

void ReadingStatsStore::getWeekStatus(const char* language, const uint16_t todayYear, const uint8_t todayMonth,
                                      const uint8_t todayDay, const int todayDow, bool readDays[7]) const {
  for (int i = 0; i < 7; i++) readDays[i] = false;
  for (int i = 0; i <= todayDow; i++) {
    uint16_t y = todayYear;
    uint8_t m = todayMonth, d = todayDay;
    subtractDays(y, m, d, todayDow - i);
    readDays[i] = readOn(language, accountFor(language), y, m, d);
  }
}

void ReadingStatsStore::getMonthStatus(const char* language, const uint16_t year, const uint8_t month,
                                       bool out[32]) const {
  for (int i = 0; i < 32; i++) out[i] = false;
  if (const auto* g = accountFor(language)) {
    for (int d = 1; d <= daysInMonth(year, month); d++) out[d] = readOn(language, g, year, month, d);
    return;
  }
  char lang[4];
  normalizeLanguage(language, lang);
  for (const auto& e : languageDays) {
    if (memcmp(e.language, lang, sizeof(lang)) != 0 || e.minutesRead == 0) continue;
    if (e.year == year && e.month == month && e.day >= 1 && e.day <= 31) out[e.day] = true;
  }
}

int ReadingStatsStore::getDaysReadInMonth(const char* language, const uint16_t year, const uint8_t month) const {
  bool status[32];
  getMonthStatus(language, year, month, status);
  int count = 0;
  const int dim = daysInMonth(year, month);
  for (int d = 1; d <= dim; d++) {
    if (status[d]) count++;
  }
  return count;
}

ReadingStatsStore::BestDay ReadingStatsStore::getBestDay(const char* language) const {
  BestDay best;
  int32_t bestEpoch = 0;
  const auto consider = [&](const uint16_t year, const uint8_t month, const uint8_t day, const uint16_t minutes) {
    if (minutes == 0 || minutes < best.minutes) return;
    const int32_t epoch = daysSinceEpoch(year, month, day);
    if (minutes == best.minutes && epoch >= bestEpoch) return;
    best = {year, month, day, minutes};
    bestEpoch = epoch;
  };
  if (!language) {
    for (const auto& d : days) consider(d.year, d.month, d.day, d.minutesRead);
    return best;
  }
  char lang[4];
  normalizeLanguage(language, lang);
  for (const auto& e : languageDays) {
    if (memcmp(e.language, lang, sizeof(lang)) == 0) consider(e.year, e.month, e.day, e.minutesRead);
  }
  return best;
}

uint16_t ReadingStatsStore::getBooksFinished(const char* language) const {
  const auto* g = accountFor(language);
  return static_cast<uint16_t>(
      std::min<uint32_t>(g ? accountFinished(language, *g) : localFinished(language), UINT16_MAX));
}

uint16_t ReadingStatsStore::getBooksFinished() const { return getBooksFinished(nullptr); }

void ReadingStatsStore::markBookFinished(const std::string& bookPath) {
  if (std::any_of(finishedBookPaths.begin(), finishedBookPaths.end(),
                  [&bookPath](const std::string& p) { return p == bookPath; })) {
    return;
  }
  // Its stand-in from the server goes: the book now counts under its own path.
  const std::string remote = remoteFinishedPath(bookdownload::nameHash(bookPath));
  const auto stale = std::find(finishedBookPaths.begin(), finishedBookPaths.end(), remote);
  if (stale != finishedBookPaths.end()) finishedBookPaths.erase(stale);
  finishedBookPaths.push_back(bookPath);
  // max(), not assignment: after a truncated load the path list can hold fewer entries than the
  // count the file's header reported, and a finished-book tally must never count down (only Mark as
  // Unread takes a book off: unmarkBookFinished()).
  booksFinished = std::max(booksFinished, static_cast<uint16_t>(finishedBookPaths.size()));
}

void ReadingStatsStore::unmarkBookFinished(const std::string& bookPath) {
  const std::string remote = remoteFinishedPath(bookdownload::nameHash(bookPath));
  const auto end = std::remove_if(finishedBookPaths.begin(), finishedBookPaths.end(),
                                  [&](const std::string& p) { return p == bookPath || p == remote; });
  const auto removed = static_cast<uint16_t>(finishedBookPaths.end() - end);
  finishedBookPaths.erase(end, finishedBookPaths.end());
  booksFinished = std::max(static_cast<uint16_t>(booksFinished > removed ? booksFinished - removed : 0),
                           static_cast<uint16_t>(finishedBookPaths.size()));
}

uint16_t ReadingStatsStore::getMinutesForDay(uint16_t year, uint8_t month, uint8_t day) const {
  // Back to front: every caller here asks about recent days (today, this week, the month on
  // screen), which now sit at the end of a potentially years-long history.
  const auto it = std::find_if(days.rbegin(), days.rend(), [year, month, day](const DailyReading& d) {
    return d.year == year && d.month == month && d.day == day;
  });
  return it == days.rend() ? 0 : it->minutesRead;
}

int ReadingStatsStore::getStreak(uint16_t todayYear, uint8_t todayMonth, uint8_t todayDay) const {
  if (const auto* g = accountFor(nullptr)) return accountStreak(nullptr, *g, todayYear, todayMonth, todayDay);
  // Backwards through the sorted history, rather than probing one candidate date per day.
  if (days.empty()) return 0;
  int expected = daysSinceEpoch(todayYear, todayMonth, todayDay);
  // Until today is read the streak runs to yesterday, as accountStreak() counts it.
  if (getMinutesForDay(todayYear, todayMonth, todayDay) == 0) expected--;

  int streak = 0;
  for (auto it = days.rbegin(); it != days.rend(); ++it) {
    if (it->minutesRead == 0) continue;
    const int e = daysSinceEpoch(it->year, it->month, it->day);
    if (e > expected) continue;  // days after today (a clock jump) do not extend today's streak
    if (e != expected) break;    // a gap ends it
    streak++;
    expected--;
  }
  return streak;
}

int ReadingStatsStore::getLongestStreak() const {
  // Single pass over sorted history: no scratch buffer (the old int[365] lived on the STACK,
  // which an unbounded history would overflow) and no O(n^2) sort.
  int maxStreak = 0, cur = 0, prev = 0;
  for (const auto& d : days) {
    if (d.minutesRead == 0) continue;
    const int e = daysSinceEpoch(d.year, d.month, d.day);
    if (cur == 0) {
      cur = 1;
    } else if (e == prev + 1) {
      cur++;
    } else if (e != prev) {
      cur = 1;
    }
    prev = e;
    if (cur > maxStreak) maxStreak = cur;
  }
  const auto* g = accountFor(nullptr);
  return g ? std::max<int>({maxStreak, g->longestStreak, accountRecentRun(nullptr, *g)}) : maxStreak;
}

int ReadingStatsStore::getDaysRead() const {
  if (const auto* g = accountFor(nullptr)) return accountDaysRead(nullptr, *g);
  return static_cast<int>(days.size());
}

uint32_t ReadingStatsStore::getTotalMinutes() const { return getTotalMinutes(nullptr); }

uint16_t ReadingStatsStore::getMinutesThisWeek(uint16_t todayYear, uint8_t todayMonth, uint8_t todayDay) const {
  return getMinutesThisWeek(nullptr, todayYear, todayMonth, todayDay);
}

void ReadingStatsStore::getWeekStatus(uint16_t todayYear, uint8_t todayMonth, uint8_t todayDay, int todayDow,
                                      bool readDays[7]) const {
  for (int i = 0; i < 7; i++) readDays[i] = false;
  for (int i = 0; i <= todayDow; i++) {
    uint16_t y = todayYear;
    uint8_t m = todayMonth, d = todayDay;
    subtractDays(y, m, d, todayDow - i);
    readDays[i] = readOn(nullptr, accountFor(nullptr), y, m, d);
  }
}

void ReadingStatsStore::getMonthStatus(uint16_t year, uint8_t month, bool out[32]) const {
  for (int i = 0; i < 32; i++) out[i] = false;
  const auto* g = accountFor(nullptr);
  const int dim = daysInMonth(year, month);
  for (int d = 1; d <= dim; d++) out[d] = readOn(nullptr, g, year, month, static_cast<uint8_t>(d));
}

int ReadingStatsStore::getDaysReadInMonth(uint16_t year, uint8_t month) const {
  bool status[32];
  getMonthStatus(year, month, status);
  return static_cast<int>(std::count(status + 1, status + 32, true));
}

bool ReadingStatsStore::saveToFile() const {
  // recoverInterruptedSave() on another task must not take the temp file away.
  std::lock_guard<std::recursive_mutex> lock(journalMutex());
  StagedFile out;
  if (!out.open("STAT", statsPath(), statsTempPath())) return false;
  out.put(&STATS_VERSION, 1);
  // days never exceeds MAX_DAYS in memory, so this only guards the 16-bit field.
  const uint16_t count = static_cast<uint16_t>(std::min<size_t>(days.size(), UINT16_MAX));
  out.put(&count, 2);
  out.put(&booksFinished, 2);
  for (uint16_t i = 0; i < count; i++) {
    out.put(&days[i], sizeof(DailyReading));
  }
  // Write finished book paths
  uint16_t pathCount = static_cast<uint16_t>(finishedBookPaths.size());
  out.put(&pathCount, 2);
  for (const auto& p : finishedBookPaths) {
    uint16_t len = static_cast<uint16_t>(p.size());
    out.put(&len, 2);
    out.put(p.data(), len);
  }
  // Per-book block (v3+)
  uint16_t bookCount = static_cast<uint16_t>(books.size());
  out.put(&bookCount, 2);
  for (const auto& b : books) {
    uint16_t pathLen = static_cast<uint16_t>(b.path.size());
    out.put(&pathLen, 2);
    out.put(b.path.data(), pathLen);
    uint8_t langLen = static_cast<uint8_t>(b.language.size());
    out.put(&langLen, 1);
    out.put(b.language.data(), langLen);
    out.put(&b.minutesRead, 4);
    out.put(&b.lastReadDay, 4);
  }
  // Per-day-per-language block (v4+). Fields written individually rather than as a struct blob:
  // LanguageDaily has trailing padding on some targets, and a padded layout would not survive a
  // format change on the reading side.
  // 16-bit count, as the format defines; clamped rather than silently truncated lower.
  const uint16_t langDayCount = static_cast<uint16_t>(std::min<size_t>(languageDays.size(), UINT16_MAX));
  out.put(&langDayCount, 2);
  size_t written = 0;
  for (const auto& e : languageDays) {
    if (written++ >= langDayCount) break;
    out.put(&e.year, 2);
    out.put(&e.month, 1);
    out.put(&e.day, 1);
    out.put(e.language, 4);
    out.put(&e.minutesRead, 2);
  }
  out.put(&foldedJournalBytes, 4);
  out.put(&foldedJournalHash, 4);
  out.put(timeOfDayMinutes, sizeof(timeOfDayMinutes));  // v5
  out.put(timeOfDayBase, sizeof(timeOfDayBase));
  out.put(&pagesTurned, sizeof(pagesTurned));  // v6
  out.put(charsRead, sizeof(charsRead));       // v7
  if (out.commit()) return true;
  LOG_ERR("STAT", "Stats save failed; previous file kept");
  return false;
}

bool ReadingStatsStore::loadMainFile(const size_t pendingRecords) {
  HalFile f;
  if (!Storage.openFileForRead("STAT", statsPath().c_str(), f)) return false;
  // Shorter than its own header (an older firmware's in-place save cut off by power loss): no
  // history to keep, as opposed to a read error, which leaves the file for the next try.
  if (f.size() < 5) return true;
  uint8_t version;
  if (f.read(&version, 1) != 1 || !plausibleStatsVersion(version)) {
    f.close();
    return false;
  }
  uint16_t count;
  if (f.read(reinterpret_cast<uint8_t*>(&count), 2) != 2) {
    f.close();
    return false;
  }
  if (version >= 2) {
    if (f.read(reinterpret_cast<uint8_t*>(&booksFinished), 2) != 2) {
      f.close();
      return false;
    }
  }
  // Keep the most recent MAX_DAYS and CONSUME the rest: skipping them by clamping `count`
  // would leave the file positioned mid-block and misalign everything after it.
  days.clear();
  const size_t keepDays = std::min<size_t>(count, MAX_DAYS);
  for (size_t i = 0; i + keepDays < count; i++) {
    DailyReading discard;
    if (f.read(reinterpret_cast<uint8_t*>(&discard), sizeof(DailyReading)) != sizeof(DailyReading)) break;
  }
  // Room for the journal's records too, so replaying them never regrows the table.
  const size_t dayCapacity = keepDays + pendingRecords;
  if (!tableFits(dayCapacity * sizeof(DailyReading))) return false;
  days.reserve(dayCapacity);
  for (size_t i = 0; i < keepDays; i++) {
    DailyReading dr;
    if (f.read(reinterpret_cast<uint8_t*>(&dr), sizeof(DailyReading)) != sizeof(DailyReading)) break;
    // Drop entries recorded while the system clock was unset (RTC-less devices booted at the
    // 1970 epoch before HalClock::restoreSystemTime existed) -- they are misdated garbage that
    // pollutes streaks, totals, and the calendar.
    if (dr.year < 2020) continue;
    days.push_back(dr);
  }
  // The streak passes assume ascending order. Normally one comparison pass, since files are
  // written in order; a file that is not must not silently yield wrong streaks.
  if (!std::is_sorted(days.begin(), days.end(), [](const DailyReading& a, const DailyReading& b) {
        return daysSinceEpoch(a.year, a.month, a.day) < daysSinceEpoch(b.year, b.month, b.day);
      })) {
    std::sort(days.begin(), days.end(), [](const DailyReading& a, const DailyReading& b) {
      return daysSinceEpoch(a.year, a.month, a.day) < daysSinceEpoch(b.year, b.month, b.day);
    });
  }
  // Read finished book paths
  finishedBookPaths.clear();
  bool pathsIntact = false;
  uint16_t pathCount = 0;
  if (f.read(reinterpret_cast<uint8_t*>(&pathCount), 2) == 2 && pathCount <= 500) {
    pathsIntact = true;
    for (int i = 0; i < pathCount; i++) {
      uint16_t len = 0;
      if (f.read(reinterpret_cast<uint8_t*>(&len), 2) != 2 || len > 500) {
        pathsIntact = false;
        break;
      }
      std::string p(len, '\0');
      if (f.read(reinterpret_cast<uint8_t*>(&p[0]), len) != len) {
        pathsIntact = false;
        break;
      }
      finishedBookPaths.push_back(std::move(p));
    }
    // Only trust the list's length once it read whole. On a truncated file the header's count is
    // the better answer: leaving a non-zero booksFinished beside a partial list would let
    // markBookFinished() overwrite the real total with the partial one on the next save.
    if (pathsIntact) booksFinished = static_cast<uint16_t>(finishedBookPaths.size());
  }
  // Per-book block (v3+). Only readable when the paths block above was consumed whole -- a short
  // read there leaves the file position mid-record, so anything after it is misaligned garbage.
  books.clear();
  bool booksIntact = false;
  if (version >= 3 && pathsIntact) {
    uint16_t bookCount = 0;
    if (f.read(reinterpret_cast<uint8_t*>(&bookCount), 2) == 2 && bookCount <= MAX_BOOKS) {
      const size_t bookCapacity = std::min<size_t>(bookCount + pendingRecords, MAX_BOOKS);
      if (!tableFits(bookCapacity * sizeof(BookReading))) return false;
      books.reserve(bookCapacity);
      for (int i = 0; i < bookCount; i++) {
        BookReading b;
        uint16_t pathLen = 0;
        if (f.read(reinterpret_cast<uint8_t*>(&pathLen), 2) != 2 || pathLen > 500) break;
        b.path.assign(pathLen, '\0');
        if (pathLen && f.read(reinterpret_cast<uint8_t*>(&b.path[0]), pathLen) != pathLen) break;
        uint8_t langLen = 0;
        if (f.read(&langLen, 1) != 1 || langLen > MAX_STORED_LANGUAGE) break;
        b.language.assign(langLen, '\0');
        if (langLen && f.read(reinterpret_cast<uint8_t*>(&b.language[0]), langLen) != langLen) break;
        if (f.read(reinterpret_cast<uint8_t*>(&b.minutesRead), 4) != 4) break;
        if (f.read(reinterpret_cast<uint8_t*>(&b.lastReadDay), 4) != 4) break;
        books.push_back(std::move(b));
      }
      // Only a complete block leaves the file positioned at the start of the next one; any
      // short read above stopped mid-record.
      booksIntact = books.size() == bookCount;
    }
  }
  // Per-day-per-language block (v4+)
  languageDays.clear();
  if (version >= 4 && booksIntact) {
    uint16_t langDayCount = 0;
    if (f.read(reinterpret_cast<uint8_t*>(&langDayCount), 2) == 2) {
      // Same bounded-tail read as the day block above: a uint16 count is 640KB of records at
      // worst, and reserve() aborts under -fno-exceptions rather than failing.
      const size_t keepLang = std::min<size_t>(langDayCount, MAX_LANG_DAYS);
      for (size_t i = 0; i + keepLang < langDayCount; i++) {
        uint8_t discard[10];
        if (f.read(discard, sizeof(discard)) != sizeof(discard)) break;
      }
      const size_t langCapacity = keepLang + pendingRecords;  // see days
      if (!tableFits(langCapacity * sizeof(LanguageDaily))) return false;
      languageDays.reserve(langCapacity);
      bool langIntact = true;
      for (size_t i = 0; i < keepLang && langIntact; i++) {
        LanguageDaily e{};
        langIntact = f.read(reinterpret_cast<uint8_t*>(&e.year), 2) == 2 && f.read(&e.month, 1) == 1 &&
                     f.read(&e.day, 1) == 1 && f.read(reinterpret_cast<uint8_t*>(e.language), 4) == 4 &&
                     f.read(reinterpret_cast<uint8_t*>(&e.minutesRead), 2) == 2;
        e.language[3] = '\0';  // a corrupt record must not leave an unterminated tag
        if (langIntact && e.year >= 2020) languageDays.push_back(e);  // same unset-clock rule as days
      }
      // The journal prefix this file already holds (see compact()); absent in older files. A file
      // damaged before this point reads as holding none, so the whole journal is replayed.
      if (!langIntact || f.read(reinterpret_cast<uint8_t*>(&foldedJournalBytes), 4) != 4 ||
          f.read(reinterpret_cast<uint8_t*>(&foldedJournalHash), 4) != 4) {
        foldedJournalBytes = 0;
        foldedJournalHash = 0;
      } else if (version >= 5) {
        const bool onCard = f.size() - f.position() >= sizeof(timeOfDayMinutes) + sizeof(timeOfDayBase);
        if (f.read(reinterpret_cast<uint8_t*>(timeOfDayMinutes), sizeof(timeOfDayMinutes)) !=
                sizeof(timeOfDayMinutes) ||
            f.read(reinterpret_cast<uint8_t*>(timeOfDayBase), sizeof(timeOfDayBase)) != sizeof(timeOfDayBase)) {
          // Bytes that are there but did not read are a card error: no load, so no save drops them.
          if (onCard) return false;
          memset(timeOfDayMinutes, 0, sizeof(timeOfDayMinutes));
          memset(timeOfDayBase, 0, sizeof(timeOfDayBase));
        } else if (version >= 6) {
          const bool pagesOnCard = f.size() - f.position() >= sizeof(pagesTurned);
          if (f.read(reinterpret_cast<uint8_t*>(&pagesTurned), sizeof(pagesTurned)) != sizeof(pagesTurned)) {
            if (pagesOnCard) return false;
            pagesTurned = 0;
          } else if (version >= 7) {
            const bool charsOnCard = f.size() - f.position() >= sizeof(charsRead);
            if (f.read(reinterpret_cast<uint8_t*>(charsRead), sizeof(charsRead)) != sizeof(charsRead)) {
              if (charsOnCard) return false;
              std::fill(std::begin(charsRead), std::end(charsRead), CharsRead{});
            }
          }
        }
      }
      // Same ordering guarantee as days, for the same passes.
      const auto byDate = [](const LanguageDaily& a, const LanguageDaily& b) {
        return daysSinceEpoch(a.year, a.month, a.day) < daysSinceEpoch(b.year, b.month, b.day);
      };
      if (!std::is_sorted(languageDays.begin(), languageDays.end(), byDate)) {
        std::stable_sort(languageDays.begin(), languageDays.end(), byDate);
      }
    }
  }
  f.close();
  return true;
}

namespace {
uint32_t fnv1a(uint32_t h, const uint8_t* p, const size_t n) {
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}
constexpr uint32_t FNV_BASIS = 2166136261u;
uint32_t pathHash(const std::string& s) {
  return fnv1a(FNV_BASIS, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

bool skipBytes(HalFile& f, size_t n) {
  uint8_t buf[64];
  while (n) {
    const size_t k = std::min(n, sizeof(buf));
    if (f.read(buf, k) != static_cast<int>(k)) return false;
    n -= k;
  }
  return true;
}

// One journal record: magic, date, minutes, then three length-prefixed strings (language, book
// path, finished path). Built whole so it goes to the card in one write.
void appendString(std::string& out, const char* s, const size_t maxLen) {
  const auto len = static_cast<uint16_t>(s ? strnlen(s, maxLen) : 0);
  out.append(reinterpret_cast<const char*>(&len), 2);
  if (len) out.append(s, len);
}
bool readString(HalFile& f, std::string& out, const size_t maxLen) {
  uint16_t len = 0;
  if (f.read(reinterpret_cast<uint8_t*>(&len), 2) != 2 || len > maxLen) return false;
  out.assign(len, '\0');
  return len == 0 || f.read(reinterpret_cast<uint8_t*>(&out[0]), len) == static_cast<int>(len);
}
struct JournalRecord {
  uint16_t year = 0;
  uint8_t month = 0;
  uint8_t day = 0;
  uint16_t minutes = 0;
  std::string language, bookPath, finishedPath;
  // A time-of-day record (see TIME_OF_DAY_MARK), read as one that changes nothing else.
  uint8_t timeOfDay = ReadingStatsStore::NO_TIME_OF_DAY;
  uint16_t timeOfDayMinutes = 0;
  uint32_t pages = 0;        // of a page-turn record (see PAGES_MARK)
  uint8_t charLanguage = 0;  // of a characters record (see CHARS_MARK)
  CharsRead charsRead;
};
bool readRecord(HalFile& f, JournalRecord& r) {
  uint8_t magic = 0;
  const bool ok = f.read(&magic, 1) == 1 && magic == JOURNAL_RECORD_MAGIC &&
                  f.read(reinterpret_cast<uint8_t*>(&r.year), 2) == 2 && f.read(&r.month, 1) == 1 &&
                  f.read(&r.day, 1) == 1 && f.read(reinterpret_cast<uint8_t*>(&r.minutes), 2) == 2 &&
                  readString(f, r.language, MAX_STORED_LANGUAGE) && readString(f, r.bookPath, MAX_STORED_PATH) &&
                  readString(f, r.finishedPath, MAX_STORED_PATH);
  r.timeOfDay = ReadingStatsStore::NO_TIME_OF_DAY;
  r.timeOfDayMinutes = 0;
  r.pages = 0;
  r.charsRead = {};
  if (ok && r.minutes == 0 && r.language.size() == 5 && r.language[0] == PAGES_MARK && r.finishedPath.empty()) {
    memcpy(&r.pages, &r.language[1], 4);
    r.language.clear();
  }
  if (ok && r.minutes == 0 && r.language.size() == CHARS_FIELD_BYTES && r.language[0] == CHARS_MARK &&
      r.bookPath.empty() && r.finishedPath.empty()) {
    r.charLanguage = static_cast<uint8_t>(r.language[1]);
    memcpy(&r.charsRead.chars, &r.language[2], 4);
    memcpy(&r.charsRead.seconds, &r.language[6], 4);
    r.language.clear();
  }
  if (ok && r.minutes == 0 && r.language.size() == 4 && r.language[0] == TIME_OF_DAY_MARK && r.bookPath.empty() &&
      r.finishedPath.empty()) {
    r.timeOfDay = static_cast<uint8_t>(r.language[1]);
    memcpy(&r.timeOfDayMinutes, &r.language[2], 2);
    r.language.clear();
  }
  return ok;
}

// Size and hash of the whole journal: what compact() records as folded into the stats file.
void journalDigest(uint32_t& bytes, uint32_t& hash) {
  bytes = 0;
  hash = FNV_BASIS;
  HalFile f;
  if (!Storage.openFileForRead("STAT", journalPath().c_str(), f)) return;
  uint8_t buf[64];
  int k;
  while ((k = f.read(buf, sizeof(buf))) > 0) {
    hash = fnv1a(hash, buf, static_cast<size_t>(k));
    bytes += static_cast<uint32_t>(k);
  }
}

// Opens the journal positioned after the prefix a stats file already holds, so a fold whose
// journal removal was interrupted is never counted twice. A journal that does not start with that
// prefix is a new one, read from the start.
bool openUnfoldedJournal(HalFile& f, const uint32_t foldedBytes, const uint32_t foldedHash) {
  if (!Storage.openFileForRead("STAT", journalPath().c_str(), f)) return false;
  if (foldedBytes == 0 || f.size() < foldedBytes) return skipBytes(f, JOURNAL_HEADER_BYTES);
  uint32_t hash = FNV_BASIS;
  uint8_t buf[64];
  size_t left = foldedBytes;
  while (left) {
    const size_t k = std::min(left, sizeof(buf));
    if (f.read(buf, k) != static_cast<int>(k)) break;
    hash = fnv1a(hash, buf, k);
    left -= k;
  }
  if (left == 0 && hash == foldedHash) return true;
  f.close();
  return Storage.openFileForRead("STAT", journalPath().c_str(), f) && skipBytes(f, JOURNAL_HEADER_BYTES);
}

size_t countJournalRecords() {
  HalFile f;
  if (!Storage.openFileForRead("STAT", journalPath().c_str(), f) || !skipBytes(f, JOURNAL_HEADER_BYTES)) return 0;
  JournalRecord r;
  size_t n = 0;
  while (readRecord(f, r)) n++;
  return n;
}

// Reads only the trailer of a stats file: the journal prefix it holds (see compact()). False when the
// file does not read whole to its trailer. Same bounds as the loader, so the two agree on a file.
bool readFoldMarker(const std::string& path, uint32_t& bytes, uint32_t& hash) {
  bytes = hash = 0;
  HalFile f;
  if (!Storage.openFileForRead("STAT", path.c_str(), f) || f.size() < 5) return false;
  uint8_t version = 0;
  uint16_t count = 0, finished = 0, n = 0;
  if (f.read(&version, 1) != 1 || version < 4 || f.read(reinterpret_cast<uint8_t*>(&count), 2) != 2 ||
      f.read(reinterpret_cast<uint8_t*>(&finished), 2) != 2 || !skipBytes(f, count * sizeof(DailyReading)) ||
      f.read(reinterpret_cast<uint8_t*>(&n), 2) != 2 || n > 500) {
    return false;
  }
  std::string s;
  for (uint16_t i = 0; i < n; i++) {
    if (!readString(f, s, MAX_STORED_PATH)) return false;
  }
  if (f.read(reinterpret_cast<uint8_t*>(&n), 2) != 2 || n > ReadingStatsStore::MAX_BOOKS) return false;
  for (uint16_t i = 0; i < n; i++) {
    uint8_t langLen = 0;
    if (!readString(f, s, MAX_STORED_PATH) || f.read(&langLen, 1) != 1 || langLen > MAX_STORED_LANGUAGE ||
        !skipBytes(f, langLen + 8u)) {
      return false;
    }
  }
  uint32_t b = 0, h = 0;
  if (f.read(reinterpret_cast<uint8_t*>(&n), 2) != 2 || !skipBytes(f, n * 10u) ||
      f.read(reinterpret_cast<uint8_t*>(&b), 4) != 4 || f.read(reinterpret_cast<uint8_t*>(&h), 4) != 4 ||
      (version >= 5 && !skipBytes(f, 2 * ReadingStatsStore::TIME_OF_DAY_BUCKETS * sizeof(uint32_t))) ||
      (version >= 6 && !skipBytes(f, sizeof(uint32_t))) ||
      (version >= 7 && !skipBytes(f, ReadingStatsStore::CHARS_BLOCK_BYTES))) {
    return false;
  }
  bytes = b;
  hash = h;
  return true;
}

// Adopts the temp file of a save that a power loss cut off, before anything reads or writes the stats, but
// only when it reads whole to its trailer: the journal still holds everything a cut-off one misses.
void recoverInterruptedSave() {
  std::lock_guard<std::recursive_mutex> lock(journalMutex());
  StagedFile::recover(statsPath(), statsTempPath(), [](const std::string& temp) {
    uint32_t bytes = 0, hash = 0;
    return readFoldMarker(temp, bytes, hash);
  });
}
}  // namespace

bool ReadingStatsStore::replayJournal() {
  HalFile f;
  if (!openUnfoldedJournal(f, foldedJournalBytes, foldedJournalHash)) return true;  // nothing recorded
  // A record cut short by a power loss ends the replay; everything before it counts.
  JournalRecord r;
  while (readRecord(f, r)) {
    if (r.timeOfDay < TIME_OF_DAY_BUCKETS) timeOfDayMinutes[r.timeOfDay] += r.timeOfDayMinutes;
    pagesTurned += r.pages;
    if (r.charLanguage < CHAR_LANGUAGE_COUNT) charsRead[r.charLanguage].add(r.charsRead);
    if (r.pages > 0 && !r.bookPath.empty() && r.year >= 2020) {
      // Puts the book in the next stats upload. One without any reading time yet stays out of the table.
      const auto it =
          std::find_if(books.begin(), books.end(), [&r](const BookReading& b) { return b.path == r.bookPath; });
      if (it != books.end()) it->lastReadDay = std::max(it->lastReadDay, dayNumber(r.year, r.month, r.day));
    }
    if (r.minutes > 0) {
      if (r.year >= 2020) {  // the loader drops unset-clock days; the per-book total keeps them
        addMinutes(r.year, r.month, r.day, r.minutes);
        addLanguageMinutes(r.language.c_str(), r.minutes, r.year, r.month, r.day);
      }
      addBookMinutes(r.bookPath.c_str(), r.language.c_str(), r.minutes, r.year, r.month, r.day);
    } else if (!r.finishedPath.empty() && r.year >= 2020) {
      // A finish carries its book's language, so a book finished without reading time counts in it. Its
      // day also moves the book up for the next stats upload, which sends the change.
      addBookMinutes(r.bookPath.c_str(), r.language.c_str(), 0, r.year, r.month, r.day);
    } else if (!r.finishedPath.empty() && !r.bookPath.empty()) {
      // No clock: the newest day any book has still puts it in the next upload.
      const auto newest = std::max_element(books.begin(), books.end(), [](const BookReading& a, const BookReading& b) {
        return a.lastReadDay < b.lastReadDay;
      });
      for (auto& b : books) {
        if (b.path == r.bookPath) b.lastReadDay = newest->lastReadDay;
      }
    }
    if (!r.finishedPath.empty() && r.finishedPath[0] == UNFINISHED_MARK) {
      unmarkBookFinished(r.finishedPath.substr(1));
    } else if (!r.finishedPath.empty()) {
      markBookFinished(r.finishedPath);
    }
  }
  return true;
}

bool ReadingStatsStore::loadFromFile() {
  if (loaded) return true;
  recoverInterruptedSave();
  const size_t pending = countJournalRecords();
  if (Storage.exists(statsPath().c_str()) && !loadMainFile(pending)) {
    LOG_ERR("STAT", "Stats not loaded (unreadable or no heap: maxAlloc=%u, %u journal records)", ESP.getMaxAllocHeap(),
            static_cast<unsigned>(pending));
    release();
    return false;
  }
  replayJournal();
  loaded = true;
  return true;
}

void ReadingStatsStore::release() {
  std::vector<DailyReading>().swap(days);
  std::vector<std::string>().swap(finishedBookPaths);
  std::vector<BookReading>().swap(books);
  std::vector<LanguageDaily>().swap(languageDays);
  std::vector<StatsDigest>().swap(account);
  booksFinished = 0;
  memset(timeOfDayMinutes, 0, sizeof(timeOfDayMinutes));
  memset(timeOfDayBase, 0, sizeof(timeOfDayBase));
  pagesTurned = 0;
  std::fill(std::begin(charsRead), std::end(charsRead), CharsRead{});
  foldedJournalBytes = 0;
  foldedJournalHash = 0;
  loaded = false;
}

bool ReadingStatsStore::record(const Change& change) {
  std::string rec;
  // An unfinished book goes in the finished-path field behind its mark.
  std::string unfinished;
  if (change.unfinished && change.finishedPath) {
    unfinished.reserve(1 + strnlen(change.finishedPath, MAX_STORED_PATH));
    unfinished.push_back(UNFINISHED_MARK);
    unfinished.append(change.finishedPath, strnlen(change.finishedPath, MAX_STORED_PATH - 1));
  }
  const char* finishedField = change.unfinished && change.finishedPath ? unfinished.c_str() : change.finishedPath;
  const bool timed = change.minutes > 0 && change.timeOfDay < TIME_OF_DAY_BUCKETS;
  const int charLanguage = change.chars > 0 || change.charSeconds > 0 ? charLanguageIndex(change.language) : -1;
  rec.reserve(JOURNAL_HEADER_BYTES + 4 * 13 + MAX_STORED_LANGUAGE + 4 + 5 + CHARS_FIELD_BYTES +
              (change.bookPath ? strnlen(change.bookPath, MAX_STORED_PATH) : 0) +
              (finishedField ? strnlen(finishedField, MAX_STORED_PATH) : 0));
  const auto appendHeader = [&rec, &change](const uint16_t minutes) {
    rec.push_back(static_cast<char>(JOURNAL_RECORD_MAGIC));
    rec.append(reinterpret_cast<const char*>(&change.year), 2);
    rec.push_back(static_cast<char>(change.month));
    rec.push_back(static_cast<char>(change.day));
    rec.append(reinterpret_cast<const char*>(&minutes), 2);
  };
  if (change.minutes > 0 || change.finishedPath || (change.pages == 0 && charLanguage < 0)) {
    appendHeader(change.minutes);
    appendString(rec, change.language, MAX_STORED_LANGUAGE);
    appendString(rec, change.bookPath, MAX_STORED_PATH);
    appendString(rec, finishedField, MAX_STORED_PATH);
  }
  if (timed) {
    appendHeader(0);
    // Binary, so not through appendString: its bytes can be 0.
    const uint16_t len = 4;
    rec.append(reinterpret_cast<const char*>(&len), 2);
    rec.push_back(TIME_OF_DAY_MARK);
    rec.push_back(static_cast<char>(change.timeOfDay));
    rec.append(reinterpret_cast<const char*>(&change.minutes), 2);
    rec.append(4, '\0');  // no book path, no finished path
  }
  if (change.pages > 0) {
    appendHeader(0);
    const uint16_t len = 5;
    rec.append(reinterpret_cast<const char*>(&len), 2);
    rec.push_back(PAGES_MARK);
    rec.append(reinterpret_cast<const char*>(&change.pages), 4);
    appendString(rec, change.minutes > 0 ? nullptr : change.bookPath, MAX_STORED_PATH);
    appendString(rec, nullptr, MAX_STORED_PATH);
  }
  if (charLanguage >= 0) {
    appendHeader(0);
    rec.append(reinterpret_cast<const char*>(&CHARS_FIELD_BYTES), 2);
    rec.push_back(CHARS_MARK);
    rec.push_back(static_cast<char>(charLanguage));
    rec.append(reinterpret_cast<const char*>(&change.chars), 4);
    rec.append(reinterpret_cast<const char*>(&change.charSeconds), 4);
    rec.append(4, '\0');  // no book path, no finished path
  }

  std::lock_guard<std::recursive_mutex> lock(journalMutex());
  HalFile f;
  if (!Storage.openFileForAppend("STAT", journalPath().c_str(), f)) return false;
  size_t before = f.size();
  // A header cut off by a power loss would make replay misread every record after it: start over.
  if (before > 0 && before < JOURNAL_HEADER_BYTES) {
    if (!f.truncate(0)) {
      f.close();
      return false;
    }
    before = 0;
  }
  if (before == 0) {
    const uint32_t nonce = esp_random();
    std::string header(1, static_cast<char>(JOURNAL_HEADER_MAGIC));
    header.append(reinterpret_cast<const char*>(&nonce), 4);
    rec.insert(0, header);
  }
  // A short append is cut back off: a torn record would end every replay before the ones after it.
  if (f.write(rec.data(), rec.size()) != rec.size()) {
    f.truncate(before);
    f.close();
    return false;
  }
  if (f.close()) return true;
  // A failed close may still have committed the record; retrying it then would count it twice.
  HalFile check;
  return Storage.openFileForRead("STAT", journalPath().c_str(), check) && check.size() == before + rec.size();
}

ReadingStatsStore::Summary ReadingStatsStore::summarize(const uint16_t todayYear, const uint8_t todayMonth,
                                                        const uint8_t todayDay, const char* language,
                                                        const char* finishedPath) {
  Summary out;
  recoverInterruptedSave();
  const int today = daysSinceEpoch(todayYear, todayMonth, todayDay);
  char lang[4] = {};
  if (language && *language) normalizeLanguage(language, lang);

  // The table path, for what the stream below does not handle (older formats, unsorted days).
  const auto fromTables = [&]() {
    // Held so a record() on the main loop cannot add to the journal between its count and replay.
    std::lock_guard<std::recursive_mutex> lock(journalMutex());
    Summary t;
    if (loadFromFile()) {
      t.streak = getStreak(todayYear, todayMonth, todayDay);
      t.booksFinished = getBooksFinished();
      if (lang[0]) t.languageBooksFinished = getBooksFinished(lang);
      // A book finished before keeps its place: count up to it, not every finish since.
      auto it = finishedPath ? std::find(finishedBookPaths.begin(), finishedBookPaths.end(), finishedPath)
                             : finishedBookPaths.end();
      // Finished on another device: counted under its stand-in until it is finished here.
      bool viaStandIn = false;
      if (finishedPath && it == finishedBookPaths.end()) {
        it = std::find(finishedBookPaths.begin(), finishedBookPaths.end(),
                       remoteFinishedPath(bookdownload::nameHash(finishedPath)));
        viaStandIn = it != finishedBookPaths.end();
      }
      t.listRead = true;
      t.alreadyFinished = it != finishedBookPaths.end();
      if (it != finishedBookPaths.end() && it + 1 != finishedBookPaths.end()) {
        t.booksFinished = static_cast<uint16_t>(it - finishedBookPaths.begin() + 1);
        if (lang[0]) {
          t.languageBooksFinished = static_cast<uint16_t>(
              std::count_if(finishedBookPaths.begin(), it + 1, [this, &lang](const std::string& p) {
                const auto b =
                    std::find_if(books.begin(), books.end(), [&p](const BookReading& r) { return r.path == p; });
                char bookLang[4];
                normalizeLanguage(b == books.end() ? "" : b->language.c_str(), bookLang);
                return b != books.end() && memcmp(bookLang, lang, sizeof(lang)) == 0;
              }));
          // A stand-in has no language of its own; the book this stamp is for is in this one.
          if (viaStandIn) t.languageBooksFinished++;
        }
      }
    }
    release();
    return t;
  };

  // The journal past what the file holds, condensed to what the numbers need: no strings kept.
  struct Entry {
    int day;
    uint16_t minutes;
    uint32_t book;      // hash of the book path, 0 for none
    uint32_t finished;  // hash of the finished path, 0 for none
    bool unfinished;    // `finished` and its stand-in `standIn` come off the list instead
    uint32_t standIn;
    char language[4];
    bool hasLanguage;
  };
  std::vector<Entry> journal;
  {
    uint32_t foldedBytes = 0, foldedHash = 0;
    readFoldMarker(statsPath(), foldedBytes, foldedHash);
    HalFile j;
    if (openUnfoldedJournal(j, foldedBytes, foldedHash)) {
      journal.reserve(countJournalRecords());
      JournalRecord r;
      while (readRecord(j, r)) {
        Entry e{daysSinceEpoch(r.year, r.month, r.day), r.minutes, 0, 0, false, 0, {}, !r.language.empty()};
        e.unfinished = !r.finishedPath.empty() && r.finishedPath[0] == UNFINISHED_MARK;
        // A finish names its book too, with its language: see replayJournal().
        if (!r.bookPath.empty() && (r.minutes > 0 || (!r.finishedPath.empty() && !e.unfinished))) {
          e.book = pathHash(r.bookPath);
        }
        if (e.unfinished) {
          e.finished = pathHash(r.finishedPath.substr(1));
          e.standIn = pathHash(remoteFinishedPath(bookdownload::nameHash(r.finishedPath.substr(1))));
        } else if (!r.finishedPath.empty()) {
          e.finished = pathHash(r.finishedPath);
        }
        normalizeLanguage(r.language.c_str(), e.language);
        if (r.minutes > 0 && r.year < 2020) e.minutes = 0;  // dropped from days, as on replay
        journal.push_back(e);
      }
    }
  }
  // Journal minutes per day, ascending.
  std::vector<std::pair<int, uint32_t>> journalDays;
  journalDays.reserve(journal.size());
  for (const auto& e : journal) {
    if (e.minutes == 0) continue;
    auto it = std::lower_bound(journalDays.begin(), journalDays.end(), std::make_pair(e.day, uint32_t{0}));
    if (it != journalDays.end() && it->first == e.day) {
      it->second += e.minutes;
    } else {
      journalDays.insert(it, {e.day, e.minutes});
    }
  }

  HalFile f;
  const bool hasFile = Storage.openFileForRead("STAT", statsPath().c_str(), f) && f.size() >= 5;
  uint8_t version = 0;
  uint16_t count = 0, headerFinished = 0;
  if (hasFile &&
      (f.read(&version, 1) != 1 || version != STATS_VERSION || f.read(reinterpret_cast<uint8_t*>(&count), 2) != 2 ||
       f.read(reinterpret_cast<uint8_t*>(&headerFinished), 2) != 2)) {
    f.close();
    return fromTables();
  }

  // Days, file and journal merged in date order; the run of read days ending today (or yesterday, until
  // today is read) is the streak.
  int prev = INT32_MIN, run = 0, lastFileDay = INT32_MIN;
  size_t jd = 0;
  const auto takeDay = [&](const int e, const uint32_t minutes) {
    if (minutes == 0 || e > today) return;  // as getStreak(): empty days and future dates do not count
    run = (e == prev + 1) ? run + 1 : 1;
    prev = e;
  };
  const size_t skip = count > MAX_DAYS ? count - MAX_DAYS : 0;  // the loader keeps the newest MAX_DAYS
  for (size_t i = 0; hasFile && i < count; i++) {
    DailyReading d;
    if (f.read(reinterpret_cast<uint8_t*>(&d), sizeof(d)) != sizeof(d)) {
      f.close();
      return fromTables();
    }
    if (i < skip || d.year < 2020) continue;
    const int e = daysSinceEpoch(d.year, d.month, d.day);
    if (e < lastFileDay) {  // unsorted: the loader sorts, so leave it to the tables
      f.close();
      return fromTables();
    }
    lastFileDay = e;
    uint32_t minutes = d.minutesRead;
    for (; jd < journalDays.size() && journalDays[jd].first < e; jd++)
      takeDay(journalDays[jd].first, journalDays[jd].second);
    if (jd < journalDays.size() && journalDays[jd].first == e) minutes += journalDays[jd++].second;
    takeDay(e, minutes);
  }
  for (; jd < journalDays.size(); jd++) takeDay(journalDays[jd].first, journalDays[jd].second);
  out.streak = prev >= today - 1 ? run : 0;

  // Finished books: hashes of their paths, then their languages from the per-book block.
  std::vector<uint32_t> finished;
  bool pathsIntact = false;
  uint16_t pathCount = 0;
  std::string s;
  if (hasFile && f.read(reinterpret_cast<uint8_t*>(&pathCount), 2) == 2 && pathCount <= 500) {
    pathsIntact = true;
    finished.reserve(pathCount + journal.size());
    for (uint16_t i = 0; i < pathCount; i++) {
      if (!readString(f, s, MAX_STORED_PATH)) {
        pathsIntact = false;
        break;
      }
      finished.push_back(pathHash(s));
    }
  }
  uint16_t finishedCount = hasFile ? (pathsIntact ? static_cast<uint16_t>(finished.size()) : headerFinished) : 0;
  for (const auto& e : journal) {
    if (e.unfinished) {  // as unmarkBookFinished()
      const auto end = std::remove_if(finished.begin(), finished.end(),
                                      [&e](const uint32_t h) { return h == e.finished || h == e.standIn; });
      const auto removed = static_cast<uint16_t>(finished.end() - end);
      finished.erase(end, finished.end());
      finishedCount = std::max(static_cast<uint16_t>(finishedCount > removed ? finishedCount - removed : 0),
                               static_cast<uint16_t>(finished.size()));
      continue;
    }
    if (!e.finished || std::find(finished.begin(), finished.end(), e.finished) != finished.end()) continue;
    finished.push_back(e.finished);
    finishedCount = std::max(finishedCount, static_cast<uint16_t>(finished.size()));  // as markBookFinished()
  }
  out.booksFinished = finishedCount;
  // A book finished before keeps its place in the finish order; the newest finish is the total, as Insights
  // counts it.
  size_t place = finished.size();
  bool viaStandIn = false;
  if (finishedPath && *finishedPath) {
    // A list cut short by a damaged file cannot tell whether the book is in it: the tables can.
    if (hasFile && !pathsIntact) {
      f.close();
      return fromTables();
    }
    auto it = std::find(finished.begin(), finished.end(), pathHash(finishedPath));
    // Finished on another device: counted under its stand-in until it is finished here.
    if (it == finished.end()) {
      it = std::find(finished.begin(), finished.end(),
                     pathHash(remoteFinishedPath(bookdownload::nameHash(finishedPath))));
      viaStandIn = it != finished.end();
    }
    out.listRead = true;
    out.alreadyFinished = it != finished.end();
    if (it != finished.end() && it + 1 != finished.end()) {
      place = static_cast<size_t>(it - finished.begin());
      out.booksFinished = static_cast<uint16_t>(place + 1);
    }
  }

  if (lang[0]) {
    // Language per finished book: from the per-book block, then as the journal sets it.
    std::vector<std::pair<uint32_t, std::array<char, 4>>> finishedLang;
    uint16_t bookCount = 0;
    if (pathsIntact && f.read(reinterpret_cast<uint8_t*>(&bookCount), 2) == 2 && bookCount <= MAX_BOOKS) {
      std::string bookLang;
      for (uint16_t i = 0; i < bookCount; i++) {
        uint8_t langLen = 0;
        if (!readString(f, s, MAX_STORED_PATH) || f.read(&langLen, 1) != 1 || langLen > MAX_STORED_LANGUAGE) break;
        bookLang.assign(langLen, '\0');
        if ((langLen && f.read(reinterpret_cast<uint8_t*>(&bookLang[0]), langLen) != langLen) || !skipBytes(f, 8)) {
          break;
        }
        const uint32_t h = pathHash(s);
        if (std::find(finished.begin(), finished.end(), h) == finished.end()) continue;
        std::array<char, 4> code{};
        normalizeLanguage(bookLang.c_str(), code.data());
        finishedLang.push_back({h, code});
      }
    }
    for (const auto& e : journal) {
      if (!e.book || std::find(finished.begin(), finished.end(), e.book) == finished.end()) continue;
      auto it =
          std::find_if(finishedLang.begin(), finishedLang.end(), [&e](const auto& x) { return x.first == e.book; });
      if (it == finishedLang.end()) {
        finishedLang.push_back({e.book, {}});
        it = finishedLang.end() - 1;
      } else if (!e.hasLanguage) {
        continue;  // an empty tag never overwrites a known one (addBookMinutes)
      }
      memcpy(it->second.data(), e.language, 4);
    }
    for (const auto& x : finishedLang) {
      if (memcmp(x.second.data(), lang, 4) != 0) continue;
      if (place < finished.size() && std::find(finished.begin(), finished.end(), x.first) - finished.begin() >
                                         static_cast<std::ptrdiff_t>(place)) {
        continue;  // finished after the book this stamp is for
      }
      out.languageBooksFinished++;
    }
    // A stand-in has no language of its own; the book this stamp is for is in this one.
    if (viaStandIn) out.languageBooksFinished++;
  }
  return out;
}

bool ReadingStatsStore::compact() {
  std::lock_guard<std::recursive_mutex> lock(journalMutex());
  recoverInterruptedSave();
  const bool hasJournal = Storage.exists(journalPath().c_str());
  const bool hasDownload = Storage.exists(downloadPath().c_str());
  const bool hasBookDownload = Storage.exists(bookdownload::newPath().c_str());
  bool outdated = false;  // an older format: one rewrite upgrades it
  {
    HalFile f;
    uint8_t version = 0;
    if (Storage.openFileForRead("STAT", statsPath().c_str(), f) && f.size() >= 5 && f.read(&version, 1) == 1) {
      outdated = plausibleStatsVersion(version) && version != STATS_VERSION;
    }
  }
  if (!hasJournal && !outdated && !hasDownload && !hasBookDownload) return true;

  release();
  uint32_t bytes = 0, hash = 0;
  if (hasJournal) journalDigest(bytes, hash);
  // The saved file records which journal it now holds, so a removal cut short here never counts the
  // journal twice; until that save lands the journal is untouched.
  bool ok = loadFromFile();
  bool downloadIntact = true;
  bool bookDownloadMerged = false;
  std::string bookList;
  // A download is the server's data: what it adds here was counted by the overview already.
  std::vector<AccountBaseline> beforeDownload;
  const bool downloading = hasDownload || hasBookDownload;
  if (ok) {
    foldedJournalBytes = bytes;
    foldedJournalHash = hash;
    if (downloading) accountBaselines(beforeDownload);
    if (hasDownload) downloadIntact = mergeDownloadFile();
    if (hasBookDownload && bookdownload::combine(bookList)) bookDownloadMerged = mergeBookDownload(bookList);
    ok = saveToFile();
  }
  if (ok && downloading) shiftAccountBaselines(beforeDownload);
  if (ok && hasJournal) Storage.remove(journalPath().c_str());
  // A damaged download is not kept: what it held is merged, and the next refresh fetches it again.
  if (ok && hasDownload) {
    if (!downloadIntact) LOG_ERR("STAT", "Downloaded stats file damaged");
    Storage.remove(downloadPath().c_str());
  }
  // Folded in: from now on it is only the per-book copy BookStats::load() reads.
  if (ok && bookDownloadMerged) {
    bookdownload::keep(bookList);
  } else if (!bookList.empty()) {
    bookdownload::discard(bookList);  // the download stays for the next boot
  }
  if (!ok) LOG_ERR("STAT", "Stats journal not folded in; kept for the next try");
  release();
  return ok;
}

bool ReadingStatsStore::renameBooks(const std::vector<std::pair<std::string, std::string>>& moves) {
  if (moves.empty()) return true;
  const Loaded loaded;
  if (!loaded.loaded()) return false;
  ReadingStatsStore& store = getInstance();
  bool changed = false;
  for (const auto& [from, to] : moves) {
    for (BookReading& book : store.books) {
      if (book.path == from) {
        book.path = to;
        changed = true;
      }
    }
    for (std::string& finishedPath : store.finishedBookPaths) {
      if (finishedPath == from) {
        finishedPath = to;
        changed = true;
      }
    }
  }
  return !changed || store.saveToFile();
}

bool ReadingStatsStore::isFinished(const std::string& bookPath) const {
  return std::find(finishedBookPaths.begin(), finishedBookPaths.end(), bookPath) != finishedBookPaths.end();
}

bool ReadingStatsStore::hasPendingDownload() { return Storage.exists(downloadPath().c_str()); }
bool ReadingStatsStore::hasStatsFile() { return Storage.exists(statsPath().c_str()); }

bool ReadingStatsStore::saveDownload(const std::vector<DailyReading>& downloaded, const uint32_t* serverTimeOfDay,
                                     const uint32_t* uploadedTimeOfDay) {
  StagedFile out;
  if (!out.open("STAT", downloadPath(), downloadPath() + ".tmp")) return false;
  const uint16_t count = static_cast<uint16_t>(std::min<size_t>(downloaded.size(), MAX_DAYS));
  out.put(&count, 2);
  for (uint16_t i = 0; i < count; i++) out.put(&downloaded[i], sizeof(DailyReading));
  // Optional, after the days: older readers stop before it.
  if (serverTimeOfDay && uploadedTimeOfDay) {
    out.put(serverTimeOfDay, TIME_OF_DAY_BUCKETS * sizeof(uint32_t));
    out.put(uploadedTimeOfDay, TIME_OF_DAY_BUCKETS * sizeof(uint32_t));
  }
  return out.commit();
}

bool ReadingStatsStore::writeAccountFile(const std::vector<StatsDigest>& digests, const uint32_t accountKey) {
  StagedFile out;
  if (!out.open("STAT", accountPath(), accountPath() + ".tmp")) return false;
  const uint8_t header[2] = {ACCOUNT_VERSION, static_cast<uint8_t>(std::min<size_t>(digests.size(), MAX_DIGESTS))};
  out.put(header, 2);
  out.put(&accountKey, 4);
  for (uint8_t i = 0; i < header[1]; i++) out.put(&digests[i], sizeof(StatsDigest));
  return out.commit();
}

bool ReadingStatsStore::readAccountFile(std::vector<StatsDigest>& out, uint32_t& accountKey) {
  out.clear();
  HalFile f;
  uint8_t header[2] = {};
  if (!Storage.openFileForRead("STAT", accountPath().c_str(), f) || f.read(header, 2) != 2 ||
      header[0] != ACCOUNT_VERSION || header[1] == 0 || header[1] > MAX_DIGESTS ||
      f.read(reinterpret_cast<uint8_t*>(&accountKey), 4) != 4) {
    return false;  // never synced, or an older format: this card's own numbers until the next sync
  }
  // At most 21 records of about 140 bytes. reserve() aborts on failure, so check the block first.
  if (!tableFits(header[1] * sizeof(StatsDigest))) {
    LOG_ERR("STAT", "Not enough heap for the account stats");
    return false;
  }
  out.resize(header[1]);
  for (auto& g : out) {
    if (f.read(reinterpret_cast<uint8_t*>(&g), sizeof(g)) != sizeof(g)) {
      out.clear();
      return false;
    }
    g.code[3] = '\0';
    g.days = std::min<uint16_t>(g.days, sizeof(g.history) * 8);
  }
  if (out[0].code[0] != '\0') out.clear();  // the first is always all languages
  return !out.empty();
}

bool ReadingStatsStore::saveAccount(std::vector<StatsDigest>& digests, const std::vector<AccountBaseline>& baselines,
                                    const uint32_t accountKey) {
  for (size_t i = 0; i < digests.size(); i++) {
    auto& g = digests[i];
    // Matched the way local days are bucketed, so "JA" or "jp" from the server finds the ja tab.
    if (i > 0) {
      char raw[4];
      memcpy(raw, g.code, sizeof(raw));
      raw[3] = '\0';
      normalizeLanguage(raw, g.code);
    }
    const auto it = std::find_if(baselines.begin(), baselines.end(), [&g](const AccountBaseline& b) {
      return memcmp(b.code, g.code, sizeof(b.code)) == 0;
    });
    g.baselineFinished = it == baselines.end() ? 0 : it->finished;
    g.baselineMinutes = it == baselines.end() ? 0 : it->minutes;
  }
  return writeAccountFile(digests, accountKey);
}

void ReadingStatsStore::accountBaselines(std::vector<AccountBaseline>& out) const {
  std::vector<LanguageSummary> languages;
  getLanguages(languages);
  out.clear();
  out.reserve(languages.size() + 1);
  out.push_back({{}, localFinished(nullptr), localMinutes(nullptr)});
  for (const auto& l : languages) {
    if (l.code[0] == '\0') continue;  // the server has no unknown-language group
    AccountBaseline b{};
    memcpy(b.code, l.code, sizeof(b.code));
    b.finished = localFinished(l.code);
    b.minutes = localMinutes(l.code);
    out.push_back(b);
  }
}

void ReadingStatsStore::shiftAccountBaselines(const std::vector<AccountBaseline>& before) const {
  std::vector<StatsDigest> digests;
  uint32_t key = 0;
  if (!readAccountFile(digests, key)) return;
  for (auto& g : digests) {
    const char* code = g.code[0] ? g.code : nullptr;
    const auto it = std::find_if(before.begin(), before.end(), [&g](const AccountBaseline& b) {
      return memcmp(b.code, g.code, sizeof(b.code)) == 0;
    });
    const uint32_t finishedBefore = it == before.end() ? 0 : it->finished;
    const uint32_t minutesBefore = it == before.end() ? 0 : it->minutes;
    g.baselineFinished += localFinished(code) - std::min(localFinished(code), finishedBefore);
    g.baselineMinutes += localMinutes(code) - std::min(localMinutes(code), minutesBefore);
  }
  if (!writeAccountFile(digests, key)) LOG_ERR("STAT", "Account baselines not updated");
}

void ReadingStatsStore::loadAccount(const uint32_t accountKey) {
  uint32_t key = 0;
  if (!readAccountFile(account, key)) return;
  if (key != accountKey) account.clear();  // another account's overview
}

const StatsDigest* ReadingStatsStore::accountFor(const char* language) const {
  if (account.empty()) return nullptr;
  if (!language) return &account[0];
  char lang[4];
  normalizeLanguage(language, lang);
  if (lang[0] == '\0') return nullptr;  // the server has no "unknown language" group
  const auto it = std::find_if(account.begin() + 1, account.end(),
                               [&lang](const StatsDigest& g) { return memcmp(g.code, lang, sizeof(lang)) == 0; });
  return it == account.end() ? nullptr : &*it;
}

namespace {
int32_t day2000(const uint16_t y, const uint8_t m, const uint8_t d) {
  return daysSinceEpoch(y, m, d) - daysSinceEpoch(2000, 1, 1);
}

bool accountRead(const StatsDigest& g, const int32_t day) {
  const int32_t n = g.anchorDay - day;
  return n >= 0 && n < g.days && (g.history[n >> 3] >> (n & 7) & 1) != 0;
}

// What this card added since the baseline. Never negative: a stats file lost since then is not
// reading taken away.
uint32_t since(const uint32_t now, const uint32_t baseline) { return now > baseline ? now - baseline : 0; }
}  // namespace

uint32_t ReadingStatsStore::localMinutes(const char* language) const {
  if (!language) {
    return std::accumulate(days.begin(), days.end(), uint32_t{0},
                           [](const uint32_t sum, const DailyReading& d) { return sum + d.minutesRead; });
  }
  char lang[4];
  normalizeLanguage(language, lang);
  return std::accumulate(languageDays.begin(), languageDays.end(), uint32_t{0},
                         [&lang](const uint32_t sum, const LanguageDaily& e) {
                           return memcmp(e.language, lang, sizeof(lang)) == 0 ? sum + e.minutesRead : sum;
                         });
}

uint32_t ReadingStatsStore::localFinished(const char* language) const {
  if (!language) return booksFinished;
  char lang[4];
  normalizeLanguage(language, lang);
  uint32_t count = 0;
  for (const auto& p : finishedBookPaths) {
    const auto it = std::find_if(books.begin(), books.end(), [&p](const BookReading& b) { return b.path == p; });
    if (it == books.end()) continue;  // evicted from the per-book block; language unknown
    char bookLang[4];
    normalizeLanguage(it->language.c_str(), bookLang);
    if (memcmp(bookLang, lang, sizeof(lang)) == 0) count++;
  }
  return count;
}

uint16_t ReadingStatsStore::localWeekMinutes(const char* language, const uint16_t y, const uint8_t m,
                                             const uint8_t d) const {
  const int dow = (dowFromDate(y, m, d) + 6) % 7;  // ISO Mon=0
  // Wider accumulator: per-day minutes saturate at UINT16_MAX, so seven of them can exceed it.
  uint32_t total = 0;
  for (int i = 0; i <= dow; i++) {
    uint16_t yy = y;
    uint8_t mm = m, dd = d;
    subtractDays(yy, mm, dd, dow - i);
    total += language ? getMinutesForDay(language, yy, mm, dd) : getMinutesForDay(yy, mm, dd);
  }
  return static_cast<uint16_t>(std::min<uint32_t>(total, UINT16_MAX));
}

bool ReadingStatsStore::readOn(const char* language, const StatsDigest* g, const uint16_t year, const uint8_t month,
                               const uint8_t day) const {
  const uint16_t own = language ? getMinutesForDay(language, year, month, day) : getMinutesForDay(year, month, day);
  return own > 0 || (g && accountRead(*g, day2000(year, month, day)));
}

// This reader's own reading days (days since 2000, minutes), overall or for one language.
template <typename F>
void ReadingStatsStore::eachLocalDay(const char* language, F&& f) const {
  if (!language) {
    for (const auto& d : days) {
      if (d.minutesRead > 0) f(day2000(d.year, d.month, d.day), d.minutesRead);
    }
    return;
  }
  char lang[4];
  normalizeLanguage(language, lang);
  for (const auto& e : languageDays) {
    if (e.minutesRead > 0 && memcmp(e.language, lang, sizeof(lang)) == 0)
      f(day2000(e.year, e.month, e.day), e.minutesRead);
  }
}

// As the app counts it: a day counts when any device read on it, and until today is read the
// streak runs to yesterday.
int ReadingStatsStore::accountStreak(const char* language, const StatsDigest& g, uint16_t y, uint8_t m,
                                     uint8_t d) const {
  if (!readOn(language, &g, y, m, d)) subtractDays(y, m, d, 1);
  int streak = 0;
  while (streak < static_cast<int>(MAX_DAYS) && readOn(language, &g, y, m, d)) {
    streak++;
    subtractDays(y, m, d, 1);
  }
  return streak;
}

// The server's count, plus this reader's days it did not have yet (read since it answered).
int ReadingStatsStore::accountDaysRead(const char* language, const StatsDigest& g) const {
  uint32_t extra = 0;
  eachLocalDay(language, [&](const int32_t day, uint16_t) {
    if (day > g.anchorDay - g.days && !accountRead(g, day)) extra++;
  });
  return static_cast<int>(g.readingDays + extra);
}

uint32_t ReadingStatsStore::accountMinutes(const char* language, const StatsDigest& g) const {
  return g.minutes + since(localMinutes(language), g.baselineMinutes);
}

void ReadingStatsStore::countAccountFinished(const uint32_t accountKey, const char* language, Summary& summary) {
  if (accountKey == 0) return;
  // The overview is about 21 digests (2.7 KB), read for the end-of-book screen only.
  std::vector<StatsDigest> digests;
  uint32_t key = 0;
  if (!readAccountFile(digests, key) || key != accountKey || digests.empty()) return;
  // summary's counts are this card's own, as localFinished() gives them: the same arithmetic as accountFinished().
  const StatsDigest& all = digests[0];
  summary.booksFinished = static_cast<uint16_t>(
      std::min<uint32_t>(all.booksFinished + since(summary.booksFinished, all.baselineFinished), UINT16_MAX));
  char lang[4];
  normalizeLanguage(language ? language : "", lang);
  if (lang[0] == '\0') return;
  const auto it = std::find_if(digests.begin() + 1, digests.end(),
                               [&lang](const StatsDigest& g) { return memcmp(g.code, lang, sizeof(lang)) == 0; });
  if (it == digests.end()) return;
  summary.languageBooksFinished = static_cast<uint16_t>(
      std::min<uint32_t>(it->booksFinished + since(summary.languageBooksFinished, it->baselineFinished), UINT16_MAX));
}

uint32_t ReadingStatsStore::accountFinished(const char* language, const StatsDigest& g) const {
  return g.booksFinished + since(localFinished(language), g.baselineFinished);
}

uint16_t ReadingStatsStore::accountWeekMinutes(const char* language, const StatsDigest& g, const uint16_t y,
                                               const uint8_t m, const uint8_t d) const {
  const int32_t today = day2000(y, m, d);
  const int32_t monday = today - (dowFromDate(y, m, d) + 6) % 7;
  // An answer from an earlier week: everything read this week came after it, on this card.
  if (g.anchorDay < monday || g.anchorDay > today) return localWeekMinutes(language, y, m, d);
  const uint32_t total = g.weekMinutes + since(localMinutes(language), g.baselineMinutes);
  return static_cast<uint16_t>(std::min<uint32_t>(total, UINT16_MAX));
}

// The run up to this card's latest reading day after the server answered, which may have outgrown the
// server's longest streak since.
int ReadingStatsStore::accountRecentRun(const char* language, const StatsDigest& g) const {
  int32_t last = g.anchorDay;
  eachLocalDay(language, [&last](const int32_t day, uint16_t) { last = std::max(last, day); });
  if (last == g.anchorDay) return 0;
  uint16_t y = 2100;  // day2000's inverse: count back from a fixed date
  uint8_t m = 1, d = 1;
  subtractDays(y, m, d, day2000(2100, 1, 1) - last);
  int run = 0;
  while (run < static_cast<int>(MAX_DAYS) && readOn(language, &g, y, m, d)) {
    run++;
    subtractDays(y, m, d, 1);
  }
  return run;
}

// The server's per-book list (the whole of it, see bookdownload::combine()), for what the reading stats keep
// across books: minutes per language
// per day (the sum of that language's books) and books finished that this card never finished.
bool ReadingStatsStore::mergeBookDownload(const std::string& list) {
  struct LanguageDay {
    char language[4];
    int32_t epoch;
    BookDay day;
  };
  struct Ctx {
    std::vector<LanguageDay> days;
    std::vector<uint32_t> finished;
    size_t limit{};
  } ctx;
  // Sized from the list itself, bounded like the tables: a reserve that cannot be served aborts.
  std::vector<BookDay> scratch;
  struct Counts {
    size_t days = 0;
    size_t finished = 0;
  } counts;
  bookdownload::forEach(list, scratch, &counts,
                        [](void* p, const bookdownload::Book& book, const std::vector<BookDay>& days) {
                          auto& c = *static_cast<Counts*>(p);
                          c.days += days.size();
                          if (book.finished) c.finished++;
                        });
  ctx.limit = std::min<size_t>(counts.days, MAX_LANG_DAYS * 4);
  if (!tableFits(ctx.limit * sizeof(LanguageDay) + counts.finished * sizeof(uint32_t))) {
    LOG_ERR("STAT", "Downloaded book stats kept for the next boot");
    return false;
  }
  ctx.days.reserve(ctx.limit);
  ctx.finished.reserve(counts.finished);
  bookdownload::forEach(list, scratch, &ctx,
                        [](void* p, const bookdownload::Book& book, const std::vector<BookDay>& days) {
                          auto& c = *static_cast<Ctx*>(p);
                          if (book.finished) c.finished.push_back(book.nameHash);
                          // No language is the Unknown tab's bucket, as for a book read here without one.
                          LanguageDay e{};
                          normalizeLanguage(book.language, e.language);
                          for (const auto& d : days) {
                            if (c.days.size() >= c.limit) return;
                            e.epoch = daysSinceEpoch(d.year, d.month, d.day);
                            e.day = d;
                            c.days.push_back(e);
                          }
                        });
  // A language's day is the sum of its books' minutes that day.
  std::sort(ctx.days.begin(), ctx.days.end(), [](const LanguageDay& a, const LanguageDay& b) {
    return a.epoch != b.epoch ? a.epoch < b.epoch : memcmp(a.language, b.language, 4) < 0;
  });
  for (size_t i = 0; i < ctx.days.size();) {
    uint32_t minutes = 0;
    size_t j = i;
    for (; j < ctx.days.size() && ctx.days[j].epoch == ctx.days[i].epoch &&
           memcmp(ctx.days[j].language, ctx.days[i].language, 4) == 0;
         j++) {
      minutes += ctx.days[j].day.minutes;
    }
    const BookDay& d = ctx.days[i].day;
    mergeLanguageMinutes(ctx.days[i].language, static_cast<uint16_t>(std::min<uint32_t>(minutes, UINT16_MAX)), d.year,
                         d.month, d.day);
    i = j;
  }
  for (const uint32_t hash : ctx.finished) {
    const bool here = std::any_of(finishedBookPaths.begin(), finishedBookPaths.end(),
                                  [hash](const std::string& p) { return bookdownload::nameHash(p) == hash; });
    if (!here) markBookFinished(remoteFinishedPath(hash));
  }
  return true;
}

namespace {
// What a saved download carries for the time of day (see saveDownload).
struct DownloadTimeOfDay {
  uint32_t server[ReadingStatsStore::TIME_OF_DAY_BUCKETS];
  uint32_t uploaded[ReadingStatsStore::TIME_OF_DAY_BUCKETS];
};

// Reads the saved download's days, calling `day` for each valid one, then its optional time of day. False when
// the days are damaged; `hasTimeOfDay` tells whether the time of day was there whole.
template <typename F>
bool readDownloadFile(const size_t maxDays, F&& day, DownloadTimeOfDay& tod, bool& hasTimeOfDay) {
  hasTimeOfDay = false;
  HalFile f;
  uint16_t count = 0;
  bool intact = Storage.openFileForRead("STAT", downloadPath().c_str(), f) &&
                f.read(reinterpret_cast<uint8_t*>(&count), 2) == 2 && count <= maxDays;
  for (uint16_t i = 0; intact && i < count; i++) {
    // Through a buffer: a record at an odd offset has no alignment guarantee.
    uint8_t rec[sizeof(DailyReading)];
    intact = f.read(rec, sizeof(rec)) == sizeof(rec);
    DailyReading d;
    memcpy(&d, rec, sizeof(d));
    if (intact && d.month >= 1 && d.month <= 12 && d.day >= 1 && d.day <= 31) day(d);
  }
  hasTimeOfDay = intact && f.read(reinterpret_cast<uint8_t*>(tod.server), sizeof(tod.server)) == sizeof(tod.server) &&
                 f.read(reinterpret_cast<uint8_t*>(tod.uploaded), sizeof(tod.uploaded)) == sizeof(tod.uploaded);
  return intact;
}
}  // namespace

bool ReadingStatsStore::pendingDownloadBase(const uint32_t (&cardMinutes)[TIME_OF_DAY_BUCKETS],
                                            uint32_t (&out)[TIME_OF_DAY_BUCKETS]) {
  DownloadTimeOfDay tod;
  bool hasTimeOfDay = false;
  readDownloadFile(MAX_DAYS, [](const DailyReading&) {}, tod, hasTimeOfDay);
  for (uint8_t i = 0; hasTimeOfDay && i < TIME_OF_DAY_BUCKETS; i++) {
    out[i] = timeOfDayBaseFrom(tod.server[i], tod.uploaded[i], cardMinutes[i]);
  }
  return hasTimeOfDay;
}

// Merges the saved download into the loaded tables. False when the file is damaged; what it held
// up to there is merged.
bool ReadingStatsStore::mergeDownloadFile() {
  DownloadTimeOfDay tod;
  bool hasTimeOfDay = false;
  const bool intact = readDownloadFile(
      MAX_DAYS, [this](const DailyReading& d) { mergeMinutes(d.year, d.month, d.day, d.minutesRead); }, tod,
      hasTimeOfDay);
  for (uint8_t i = 0; hasTimeOfDay && i < TIME_OF_DAY_BUCKETS; i++) {
    timeOfDayBase[i] = timeOfDayBaseFrom(tod.server[i], tod.uploaded[i], timeOfDayMinutes[i]);
  }
  return intact;
}
