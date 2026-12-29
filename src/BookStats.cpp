#include "BookStats.h"

#include <Arduino.h>
#include <DirListing.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SdSystemDir.h>
#include <StagedFile.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <numeric>
#include <tuple>

#include "BookStatsDownload.h"
#include "ReadingStatsStore.h"
#include "stats/StatsRecords.h"

namespace {
// Resolved at use: the folder is "/.system" or "/system" depending on what the card has.
static std::string statsDir() { return sdsystem::path("bookstats"); }
constexpr uint8_t MAGIC[4] = {'B', 'K', 'S', 'T'};
// v2 dropped lastFlushMinutes when sessions moved from flush-gap inference to recordOpen.
// v3 appended the lookup and saved-sentence counters to the header; v2 files still load.
constexpr uint8_t BOOKSTATS_VERSION = 3;
// magic(4) + version(1) + sessions(4) + dayCount(4) + pathLen(2)
constexpr size_t V2_HEADER_BYTES = 15;
// + lookups(4) + sentencesSaved(4)
constexpr size_t HEADER_BYTES = V2_HEADER_BYTES + 8;
constexpr size_t DAY_RECORD_BYTES = 6;
// After the day records: year(2) + month(1) + day(1) of the first finish, then optionally the lookup
// and sentence counts at that finish (4 + 4). Older readers stop before what they do not know and
// drop it on their next save.
constexpr size_t FINISH_BYTES = 4;
constexpr size_t FINISH_COUNTS_BYTES = 8;
// Then optionally the page turns (4), their id (4) and a flag byte. A file that has them always has the finish day and
// the counts too: a day of zeros stands for none, and the flag tells whether the counts are those of the finish.
constexpr size_t PAGES_BYTES = 9;
constexpr uint8_t FLAG_FINISH_COUNTS = 1;
// Then optionally the characters read and their seconds (4 + 4), and the same two at the finish. Such a file has all
// of the above too.
constexpr size_t CHARS_BYTES = 16;

// The render task records a finish while the main loop flushes minutes into the same file. A load can finish
// a save that a power cut stopped, so it takes the lock too.
std::mutex& fileMutex() {
  static std::mutex m;
  return m;
}
constexpr uint16_t MAX_PATH_LEN = 500;  // guards reserve() against a corrupt length field

using statsrecords::getU16;
using statsrecords::getU32;
using statsrecords::putU16;
using statsrecords::putU32;

// Chronological order; the tuple compare is equivalent for valid dates.
bool byDate(const BookDay& a, const BookDay& b) {
  return std::tie(a.year, a.month, a.day) < std::tie(b.year, b.month, b.day);
}

// The path a book's insights are filed under. A .matcha volume counts as the folder it was packed
// from, so replacing one with the other keeps its insights.
std::string_view statsKey(const std::string_view path) { return FsHelpers::stripMatchaExtension(path); }
}  // namespace

std::string BookStats::filePathFor(const char* path) {
  // Same 32-bit path hash the library index and cache directories use.
  const auto h = static_cast<uint32_t>(std::hash<std::string_view>{}(statsKey(path ? path : "")));
  char buf[64];
  snprintf(buf, sizeof(buf), "%s/%08lx.bin", statsDir().c_str(), static_cast<unsigned long>(h));
  return std::string(buf);
}

namespace {
std::string_view baseName(const std::string_view path) {
  const size_t slash = path.rfind('/');
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

// The book path a history file records, from its header; false for a file that is not one.
bool readRecordedPath(HalFile& f, std::string& out) {
  uint8_t head[HEADER_BYTES];
  if (f.read(head, V2_HEADER_BYTES) != V2_HEADER_BYTES) return false;
  if (memcmp(head, MAGIC, 4) != 0 || head[4] < 2 || head[4] > BOOKSTATS_VERSION) return false;
  if (head[4] >= 3 &&
      f.read(head + V2_HEADER_BYTES, HEADER_BYTES - V2_HEADER_BYTES) != HEADER_BYTES - V2_HEADER_BYTES) {
    return false;
  }
  const uint16_t pathLen = getU16(head + 13);
  if (pathLen == 0 || pathLen > MAX_PATH_LEN) return false;
  out.assign(pathLen, '\0');
  return f.read(reinterpret_cast<uint8_t*>(&out[0]), pathLen) == pathLen;
}

std::string tempPathFor(const std::string& file) { return file + ".tmp"; }

// True when the temp file of a save holds everything its header announces.
bool wholeHistory(const std::string& temp) {
  HalFile f;
  uint8_t head[HEADER_BYTES];
  if (!Storage.openFileForRead("BSTAT", temp, f) || f.read(head, sizeof(head)) != sizeof(head) ||
      memcmp(head, MAGIC, 4) != 0 || head[4] != BOOKSTATS_VERSION) {
    return false;
  }
  const size_t size = f.size();
  const uint32_t dayCount = getU32(head + 9);
  if (dayCount > BookStats::MAX_DAYS) return false;
  const size_t days = HEADER_BYTES + getU16(head + 13) + dayCount * DAY_RECORD_BYTES;
  return size == days || size == days + FINISH_BYTES || size == days + FINISH_BYTES + FINISH_COUNTS_BYTES ||
         size == days + FINISH_BYTES + FINISH_COUNTS_BYTES + PAGES_BYTES ||
         size == days + FINISH_BYTES + FINISH_COUNTS_BYTES + PAGES_BYTES + CHARS_BYTES;
}

// Whether there is a history file, after finishing a save that a power cut stopped. Call with the file mutex held.
bool hasHistory(const std::string& file) {
  StagedFile::recover(file, tempPathFor(file), wholeHistory);
  return Storage.exists(file.c_str());
}
}  // namespace

bool BookStats::movePath(const char* fromPath, const char* toPath) {
  std::lock_guard<std::mutex> lock(fileMutex());
  return movePathLocked(fromPath, toPath);
}

bool BookStats::movePathLocked(const char* fromPath, const char* toPath) {
  if (!fromPath || !toPath || !*fromPath || !*toPath) return false;
  const std::string oldFile = filePathFor(fromPath);
  const std::string newFile = filePathFor(toPath);
  if (oldFile == newFile) return true;  // the same key (a .matcha volume and its folder)
  if (!hasHistory(oldFile)) return true;
  {
    HalFile f;
    std::string recorded;
    // Only this book's history: a hash collision leaves another book's file where it is.
    if (!Storage.openFileForRead("BSTAT", oldFile.c_str(), f) || !readRecordedPath(f, recorded) ||
        statsKey(recorded) != statsKey(fromPath)) {
      return false;
    }
  }
  if (hasHistory(newFile)) {
    LOG_ERR("BSTAT", "not moving %s: %s has history already", fromPath, toPath);
    return false;
  }
  BookStats b;
  if (!b.loadLocal(fromPath)) return false;
  b.bookPath = toPath;
  if (!b.save()) return false;
  if (!Storage.remove(oldFile.c_str())) LOG_ERR("BSTAT", "could not remove %s", oldFile.c_str());
  LOG_INF("BSTAT", "history moved: %s -> %s", fromPath, toPath);
  return true;
}

std::string BookStats::findMovedHistory(const char* bookPath) {
  const std::string_view name = baseName(statsKey(bookPath));
  if (name.empty()) return "";
  HalFile dir = Storage.open(statsDir().c_str());
  if (!dir || !dir.isDirectory()) return "";
  std::string found;
  std::string recorded;
  for (HalFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    // Also a .tmp or .bak file: after a power cut it can be all there is of a history.
    if (entry.isDirectory() || !readRecordedPath(entry, recorded)) continue;
    entry.close();
    if (baseName(statsKey(recorded)) != name || statsKey(recorded) == statsKey(bookPath)) continue;
    if (Storage.exists(recorded.c_str())) continue;            // still there: a copy, not a move
    if (statsKey(recorded) == statsKey(found)) continue;       // another file of the same history
    if (!hasHistory(filePathFor(recorded.c_str()))) continue;  // a leftover that cannot be used
    if (!found.empty()) return "";                             // two books of that name are gone: not ours to pick
    found = recorded;
  }
  // A history the listing did not reach could be a second match.
  if (listingCutShort(dir)) return "";
  return found;
}

bool BookStats::load(const char* path, const bool withServerCopy) {
  std::lock_guard<std::mutex> lock(fileMutex());
  return loadLocked(path, withServerCopy);
}

bool BookStats::loadLocked(const char* path, const bool withServerCopy) {
  serverMerged = false;
  restoredFinished = false;
  if (!loadLocal(path)) return false;
  if (withServerCopy) {
    bool finishedOnServer = false;
    serverMerged = mergeDownloaded(finishedOnServer);
    restoredFinished = serverMerged && finishedOnServer;
  }
  return true;
}

bool BookStats::loadLocal(const char* path) {
  bookPath = path ? path : "";
  clear();
  if (bookPath.empty()) return false;

  const std::string file = filePathFor(path);
  if (!hasHistory(file)) return true;  // no history yet -- the normal first-open case

  HalFile f;
  if (!Storage.openFileForRead("BSTAT", file.c_str(), f)) return false;
  bool cardError = false;
  parse(f, file, cardError);
  if (!cardError) return true;
  LOG_ERR("BSTAT", "could not read %s", file.c_str());
  clear();
  return false;
}

void BookStats::clear() {
  sessions = 0;
  lookups = 0;
  sentencesSaved = 0;
  pages = 0;
  pagesId = 0;
  days.clear();
  finished = {};
  hasFinishCounts = false;
  charsRead = {};
  finishCharsRead = {};
}

void BookStats::parse(HalFile& f, const std::string& file, bool& cardError) {
  // False at the end of a file that was cut off, and on a card error. The first is final: what was read
  // counts, and the next save writes the file whole. The second can work next time.
  size_t left = f.size();
  const auto get = [&](void* out, const size_t size) {
    if (cardError || left < size) return false;
    left -= size;
    cardError = f.read(out, size) != static_cast<int>(size);
    return !cardError;
  };

  uint8_t head[HEADER_BYTES];
  if (!get(head, V2_HEADER_BYTES) || memcmp(head, MAGIC, 4) != 0 || head[4] < 2 || head[4] > BOOKSTATS_VERSION) {
    // Start clean: a damaged or older file must not stop the recording. The next save takes it over.
    LOG_DBG("BSTAT", "ignoring unreadable/old %s", file.c_str());
    return;
  }
  const bool hasCounters = head[4] >= 3;
  if (hasCounters && !get(head + V2_HEADER_BYTES, HEADER_BYTES - V2_HEADER_BYTES)) return;
  const uint32_t storedSessions = getU32(head + 5);
  const uint32_t dayCount = getU32(head + 9);
  const uint16_t pathLen = getU16(head + 13);
  if (pathLen > MAX_PATH_LEN) {
    LOG_ERR("BSTAT", "implausible header in %s", file.c_str());
    return;
  }

  std::string storedPath(pathLen, '\0');
  if (pathLen && !get(&storedPath[0], pathLen)) return;
  if (statsKey(storedPath) != statsKey(bookPath)) {
    // Hash collision: start clean rather than credit this book with another's history.
    LOG_ERR("BSTAT", "hash collision on %s", file.c_str());
    return;
  }

  sessions = storedSessions;
  if (hasCounters) {
    lookups = getU32(head + 15);
    sentencesSaved = getU32(head + 19);
  }
  // Keep the most recent MAX_DAYS. The skipped ones are still consumed: the finish day follows them.
  const size_t keep = std::min<size_t>(dayCount, MAX_DAYS);
  uint8_t rec[DAY_RECORD_BYTES];
  for (size_t i = 0; i + keep < dayCount; i++) {
    if (!get(rec, DAY_RECORD_BYTES)) break;
  }
  days.reserve(keep);
  bool complete = true;
  for (size_t i = 0; i < keep; i++) {
    if (!get(rec, DAY_RECORD_BYTES)) {
      complete = false;
      break;
    }
    const BookDay d = statsrecords::getDay(rec);
    if (d.year < 2020) continue;  // recorded before the clock was set; misdated
    days.push_back(d);
  }
  uint8_t fin[FINISH_BYTES];
  if (complete && get(fin, FINISH_BYTES)) {
    const bool hasFinish = getU16(fin) >= 2020;
    if (hasFinish) finished = statsrecords::getDate(fin);
    uint8_t counts[FINISH_COUNTS_BYTES];
    if (get(counts, FINISH_COUNTS_BYTES)) {
      uint8_t tail[PAGES_BYTES];
      const bool hasPages = get(tail, PAGES_BYTES);
      if (hasPages) {
        pages = getU32(tail);
        pagesId = getU32(tail + 4);
      }
      hasFinishCounts = hasFinish && (!hasPages || (tail[8] & FLAG_FINISH_COUNTS) != 0);
      if (hasFinishCounts) {
        finishLookups = getU32(counts);
        finishSentences = getU32(counts + 4);
      }
      uint8_t text[CHARS_BYTES];
      if (hasPages && get(text, CHARS_BYTES)) {
        charsRead = {getU32(text), getU32(text + 4)};
        finishCharsRead = {getU32(text + 8), getU32(text + 12)};
      }
    }
  }
  // save() trims by keeping the tail, so the order has to hold for a file we did not write.
  // Normally one comparison pass.
  if (!std::is_sorted(days.begin(), days.end(), byDate)) std::sort(days.begin(), days.end(), byDate);
}

bool BookStats::mergeDownloaded(bool& finishedOnServer) {
  bookdownload::Book book;
  std::vector<BookDay> remote;
  if (bookPath.empty() || !bookdownload::find(bookdownload::nameHash(bookPath), book, remote)) return false;
  finishedOnServer = book.finished;
  bool changed = book.sessions > sessions;
  sessions = std::max(sessions, book.sessions);
  for (const auto& d : remote) {
    const auto it = std::find_if(days.begin(), days.end(), [&d](const BookDay& e) {
      return e.year == d.year && e.month == d.month && e.day == d.day;
    });
    const uint16_t have = it == days.end() ? 0 : it->minutes;
    if (d.minutes > have) {
      recordMinutes(d.year, d.month, d.day, d.minutes - have);
      changed = true;
    }
  }
  return changed;
}

bool BookStats::save() const {
  if (bookPath.empty()) return false;
  if (everyDevice) {
    LOG_ERR("BSTAT", "not saving another device's history for %s", bookPath.c_str());
    return false;
  }
  Storage.mkdir(statsDir().c_str(), true);

  const std::string file = filePathFor(bookPath.c_str());
  StagedFile f;
  if (!f.open("BSTAT", file, tempPathFor(file))) {
    LOG_ERR("BSTAT", "open for write failed: %s", file.c_str());
    return false;
  }

  const auto pathLen = static_cast<uint16_t>(bookPath.size() > MAX_PATH_LEN ? MAX_PATH_LEN : bookPath.size());
  // days never exceeds MAX_DAYS in memory; sorted (recordMinutes and load both keep it so), so
  // trimming the head would keep the most recent entries.
  const size_t dayCount = std::min<size_t>(days.size(), MAX_DAYS);
  const size_t firstDay = days.size() - dayCount;

  uint8_t head[HEADER_BYTES];
  memcpy(head, MAGIC, 4);
  head[4] = BOOKSTATS_VERSION;
  putU32(head + 5, sessions);
  putU32(head + 9, static_cast<uint32_t>(dayCount));
  putU16(head + 13, pathLen);
  putU32(head + 15, lookups);
  putU32(head + 19, sentencesSaved);
  f.put(head, sizeof(head));
  f.put(bookPath.data(), pathLen);

  for (size_t i = firstDay; i < days.size(); i++) {
    uint8_t rec[DAY_RECORD_BYTES];
    statsrecords::putDay(rec, days[i]);
    f.put(rec, DAY_RECORD_BYTES);
  }
  const bool hasChars = charsRead.chars > 0;
  const bool hasPages = pages > 0 || hasChars;
  if (finished.year != 0 || hasPages) {
    uint8_t fin[FINISH_BYTES];
    statsrecords::putDate(fin, finished);
    f.put(fin, FINISH_BYTES);
    if (hasFinishCounts || hasPages) {
      uint8_t counts[FINISH_COUNTS_BYTES];
      putU32(counts, getLookupsAtFinish());
      putU32(counts + 4, getSentencesAtFinish());
      f.put(counts, FINISH_COUNTS_BYTES);
    }
    if (hasPages) {
      uint8_t tail[PAGES_BYTES];
      putU32(tail, pages);
      putU32(tail + 4, pagesId);
      tail[8] = hasFinishCounts ? FLAG_FINISH_COUNTS : 0;
      f.put(tail, PAGES_BYTES);
    }
    if (hasChars) {
      uint8_t text[CHARS_BYTES];
      putU32(text, charsRead.chars);
      putU32(text + 4, charsRead.seconds);
      putU32(text + 8, finishCharsRead.chars);
      putU32(text + 12, finishCharsRead.seconds);
      f.put(text, CHARS_BYTES);
    }
  }
  return f.commit();
}

void BookStats::recordMinutes(const uint16_t year, const uint8_t month, const uint8_t day, const uint16_t minutes) {
  if (year < 2020) return;  // clock not set; would misdate the calendar

  // Sorted insert, so save() can trim to the most recent entries. Almost always appends; only
  // a backwards clock jump lands elsewhere.
  for (auto it = days.rbegin(); it != days.rend(); ++it) {
    if (it->year == year && it->month == month && it->day == day) {
      // Saturating: a wrap would display a small plausible number instead of an obvious fault.
      const uint32_t sum = static_cast<uint32_t>(it->minutes) + minutes;
      it->minutes = static_cast<uint16_t>(sum > UINT16_MAX ? UINT16_MAX : sum);
      return;
    }
    if (byDate(*it, BookDay{year, month, day, 0})) {
      days.insert(it.base(), {year, month, day, minutes});
      return;
    }
  }
  days.insert(days.begin(), {year, month, day, minutes});
}

bool BookStats::setDayMinutes(const char* path, const uint16_t year, const uint8_t month, const uint8_t day,
                              const uint16_t minutes, uint16_t& oldMinutes) {
  oldMinutes = 0;
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  BookStats b;
  if (!b.loadLocked(path)) return false;
  for (auto it = b.days.begin(); it != b.days.end(); ++it) {
    if (it->year != year || it->month != month || it->day != day) continue;
    oldMinutes = it->minutes;
    if (minutes == 0) {
      b.days.erase(it);
    } else {
      it->minutes = minutes;
    }
    return b.save();
  }
  if (minutes == 0) return true;
  b.recordMinutes(year, month, day, minutes);
  return b.save();
}

bool BookStats::recordOpen(const char* path) {
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  // A book with no history yet may have been moved outside the reader: its insights come along.
  bool moved = false;
  if (!hasHistory(filePathFor(path))) {
    const std::string movedFrom = findMovedHistory(path);
    if (!movedFrom.empty() && movePathLocked(movedFrom.c_str(), path)) {
      ReadingStatsStore::renameBooks({{movedFrom, path}});
      moved = true;
    }
  }
  BookStats b;
  if (!b.loadLocked(path, /*withServerCopy=*/true)) return false;
  if (!moved && !b.serverMerged) return true;  // nothing new to write
  // A book the server knows as finished, opened here for the first time since: finished here too.
  if (b.restoredFinished) {
    ReadingStatsStore::Change change;
    change.finishedPath = path;
    ReadingStatsStore::record(change);
  }
  return b.save();
}

bool BookStats::recordSession(const char* path) {
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  BookStats b;
  if (!b.loadLocked(path)) return false;
  b.sessions++;
  return b.save();
}

bool BookStats::addCounts(const char* path, const uint32_t addLookups, const uint32_t addSentences) {
  if (!path || !*path || (addLookups == 0 && addSentences == 0)) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  BookStats b;
  if (!b.loadLocked(path)) return false;
  b.lookups += addLookups;
  b.sentencesSaved += addSentences;
  return b.save();
}

bool BookStats::addMinutes(const char* path, const uint16_t year, const uint8_t month, const uint8_t day,
                           const uint16_t minutes, const uint32_t pages, const uint32_t chars,
                           const uint32_t charSeconds) {
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  BookStats b;
  if (!b.loadLocked(path)) return false;
  if (minutes > 0) b.recordMinutes(year, month, day, minutes);
  b.pages += pages;
  b.charsRead.add({chars, charSeconds});
  while (b.pages > 0 && b.pagesId == 0) b.pagesId = esp_random();
  return b.save();
}

bool BookStats::clearFinish(const char* path) {
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  BookStats b;
  if (!b.loadLocked(path)) return false;
  if (b.finished.year == 0 && !b.hasFinishCounts) return true;
  b.finished = {};
  b.hasFinishCounts = false;
  b.finishLookups = 0;
  b.finishSentences = 0;
  b.finishCharsRead = {};
  return b.save();
}

bool BookStats::recordFinish(const char* path, const uint16_t year, const uint8_t month, const uint8_t day,
                             const bool firstFinish, BookStats& out) {
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> lock(fileMutex());
  // With the server copy: days read on other devices since this book was last opened here count too.
  if (!out.loadLocked(path, /*withServerCopy=*/true)) return false;
  const auto freezeCounts = [&out] {
    out.hasFinishCounts = true;
    out.finishLookups = out.lookups;
    out.finishSentences = out.sentencesSaved;
    out.finishCharsRead = out.charsRead;
    if (!out.save()) LOG_ERR("BSTAT", "finish not saved for %s", out.bookPath.c_str());
  };
  if (out.finished.year != 0) {
    if (!out.hasFinishCounts) freezeCounts();  // finished before the counts were kept
    return true;
  }
  const BookDay today{year, month, day, 0};
  if (firstFinish) {
    if (year < 2020) return true;  // clock not set: nothing worth keeping
    out.finished = today;
    freezeCounts();
    return true;
  }
  // Finished before dates were kept, or unsure: the last reading day before this visit's reading.
  const auto last =
      std::find_if(out.days.rbegin(), out.days.rend(), [&today](const BookDay& d) { return byDate(d, today); });
  if (last != out.days.rend()) out.finished = *last;
  return true;
}

bool BookStats::getFinishDay(uint16_t& year, uint8_t& month, uint8_t& day) const {
  if (finished.year == 0) return false;
  year = finished.year;
  month = finished.month;
  day = finished.day;
  return true;
}

void BookStats::showEveryDevice(const BookDay& started, const std::vector<BookDay>& otherDays) {
  everyDevice = true;
  const auto put = [this](const BookDay& d) {
    const auto it = std::lower_bound(days.begin(), days.end(), d, byDate);
    if (it != days.end() && !byDate(d, *it)) {
      it->minutes = std::max(it->minutes, d.minutes);
    } else {
      days.insert(it, d);
    }
  };
  for (const BookDay& d : otherDays) {
    if (d.year >= 2020) put(d);
  }
  if (started.year >= 2020 && (days.empty() || byDate(started, days.front())))
    put({started.year, started.month, started.day, 0});
}

void BookStats::readUntil(const uint16_t year, const uint8_t month, const uint8_t day, uint32_t& minutes,
                          int& daysToFinish) const {
  minutes = 0;
  daysToFinish = 0;
  for (const BookDay& d : days) {
    if (std::tie(d.year, d.month, d.day) > std::tie(year, month, day)) break;  // days run oldest first
    minutes += d.minutes;
    // A day this card read with no time is not one; another device's open (showEveryDevice) is.
    if (d.minutes > 0 || everyDevice) daysToFinish++;
  }
}

uint32_t BookStats::getTotalMinutes() const {
  return std::accumulate(days.begin(), days.end(), uint32_t{0},
                         [](const uint32_t sum, const BookDay& d) { return sum + d.minutes; });
}

uint32_t BookStats::getAverageSessionMinutes() const {
  if (sessions == 0) return 0;
  return (getTotalMinutes() + sessions / 2) / sessions;  // rounded
}

void BookStats::getMonthStatus(const uint16_t year, const uint8_t month, bool out[32]) const {
  for (int i = 0; i < 32; i++) out[i] = false;
  for (const auto& d : days) {
    if (d.year == year && d.month == month && d.day >= 1 && d.day <= 31 && d.minutes > 0) out[d.day] = true;
  }
}

int BookStats::getDaysReadInMonth(const uint16_t year, const uint8_t month) const {
  bool status[32];
  getMonthStatus(year, month, status);
  int count = 0;
  const int dim = statsrecords::daysInMonth(year, month);
  for (int d = 1; d <= dim; d++) {
    if (status[d]) count++;
  }
  return count;
}
