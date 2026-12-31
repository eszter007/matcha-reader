#include "PendingSessions.h"

#include <HalStorage.h>
#include <Logging.h>
#include <SdSystemDir.h>
#include <StagedFile.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

#include "BookStats.h"
#include "ReadingStatsStore.h"
#include "sync/ReadingSessionLog.h"
#include "util/StatsDay.h"

namespace pendingsessions {

namespace {

// Record: 'S', period (int64), epoch (int64), minutes (uint16), language length (uint8) and
// bytes, book path length (uint16) and bytes.
constexpr char RECORD_MAGIC = 'S';
constexpr size_t MAX_LANGUAGE = 15;
constexpr size_t MAX_PATH = 512;

std::string pendingPath() { return sdsystem::path("stats_pending.bin"); }
std::string tempPath() { return sdsystem::path("stats_pending.tmp"); }

// Finishes a rewrite that a power cut stopped. The file before it must never come back later: some of its
// sessions are in the stats already.
void finishRewrite() { StagedFile::recover(pendingPath(), tempPath(), nullptr); }

std::mutex& fileMutex() {
  static std::mutex m;
  return m;
}

struct Session {
  int64_t period = 0;
  int64_t epoch = 0;
  uint16_t minutes = 0;
  std::string language;
  std::string bookPath;
};

std::string packSession(const Session& s) {
  const auto languageLen = static_cast<uint8_t>(std::min(s.language.size(), MAX_LANGUAGE));
  const auto pathLen = static_cast<uint16_t>(std::min(s.bookPath.size(), MAX_PATH));
  std::string rec;
  rec.reserve(1 + 8 + 8 + 2 + 1 + languageLen + 2 + pathLen);
  rec.push_back(RECORD_MAGIC);
  rec.append(reinterpret_cast<const char*>(&s.period), 8);
  rec.append(reinterpret_cast<const char*>(&s.epoch), 8);
  rec.append(reinterpret_cast<const char*>(&s.minutes), 2);
  rec.push_back(static_cast<char>(languageLen));
  rec.append(s.language.data(), languageLen);
  rec.append(reinterpret_cast<const char*>(&pathLen), 2);
  rec.append(s.bookPath.data(), pathLen);
  return rec;
}

// False at the end of the file or on a damaged record.
bool readSession(HalFile& f, Session& s) {
  uint8_t head[1 + 8 + 8 + 2 + 1];
  if (f.read(head, sizeof(head)) != static_cast<int>(sizeof(head)) || head[0] != RECORD_MAGIC) return false;
  memcpy(&s.period, head + 1, 8);
  memcpy(&s.epoch, head + 9, 8);
  memcpy(&s.minutes, head + 17, 2);
  const uint8_t languageLen = head[19];
  if (languageLen > MAX_LANGUAGE) return false;
  s.language.resize(languageLen);
  if (languageLen && f.read(reinterpret_cast<uint8_t*>(&s.language[0]), languageLen) != languageLen) return false;
  uint16_t pathLen = 0;
  if (f.read(reinterpret_cast<uint8_t*>(&pathLen), 2) != 2 || pathLen > MAX_PATH) return false;
  s.bookPath.resize(pathLen);
  if (pathLen && f.read(reinterpret_cast<uint8_t*>(&s.bookPath[0]), pathLen) != pathLen) return false;
  return true;
}

// Writes one session as flushReadingStats would have at `epoch`.
bool commit(const Session& s, const int64_t epoch) {
  const auto now = static_cast<time_t>(epoch);
  tm clock = {};
  localtime_r(&now, &clock);
  tm day = {};
  statsday::localDate(now, day);
  ReadingStatsStore::Change change;
  change.year = static_cast<uint16_t>(day.tm_year + 1900);
  change.month = static_cast<uint8_t>(day.tm_mon + 1);
  change.day = static_cast<uint8_t>(day.tm_mday);
  change.minutes = s.minutes;
  if (change.year >= 2020) change.timeOfDay = ReadingStatsStore::timeOfDay(clock.tm_hour);
  change.bookPath = s.bookPath.empty() ? nullptr : s.bookPath.c_str();
  change.language = s.language.c_str();
  if (!ReadingStatsStore::record(change)) return false;
  if (change.bookPath && !BookStats::addMinutes(change.bookPath, change.year, change.month, change.day, s.minutes)) {
    LOG_ERR("PEND", "book stats update failed (%u min not attributed)", s.minutes);
  }
  return true;
}

}  // namespace

bool add(const int64_t epoch, const uint16_t minutes, const char* bookPath, const char* language) {
  Session s;
  s.period = trustedtime::estimatePeriod();
  s.epoch = epoch;
  s.minutes = minutes;
  if (language) s.language = language;
  if (bookPath) s.bookPath = bookPath;
  std::lock_guard<std::mutex> lock(fileMutex());
  finishRewrite();
  const std::string rec = packSession(s);
  HalFile f;
  if (!Storage.openFileForAppend("PEND", pendingPath().c_str(), f)) return false;
  const size_t before = f.size();
  // A short append is cut back off: a torn record would hide every session after it.
  if (f.write(reinterpret_cast<const uint8_t*>(rec.data()), rec.size()) != rec.size()) {
    f.truncate(before);
    f.close();
    return false;
  }
  if (f.close()) return true;
  // The record can be on the card all the same; the caller would add its minutes again.
  HalFile check;
  return Storage.openFileForRead("PEND", pendingPath().c_str(), check) && check.size() == before + rec.size();
}

void flush() {
  std::lock_guard<std::mutex> lock(fileMutex());
  int64_t delta = 0;
  int64_t correctedPeriod = 0;
  const bool hasCorrection = trustedtime::clockCorrection(delta, correctedPeriod);
  // The session log needs it too, for the sessions uploaded after it is forgotten here.
  if (hasCorrection && !readingSessionLog::recordClockCorrection(correctedPeriod, delta)) return;
  const std::string path = pendingPath();
  finishRewrite();
  if (!Storage.exists(path.c_str())) {
    if (hasCorrection) trustedtime::clearClockCorrection();
    return;
  }
  const auto now = static_cast<int64_t>(time(nullptr));

  HalFile in;
  if (!Storage.openFileForRead("PEND", path.c_str(), in)) return;
  // Opened before anything is written, so a failure cannot leave sessions both written and kept.
  StagedFile kept;
  if (!kept.open("PEND", path, tempPath())) return;
  int written = 0;
  int held = 0;
  bool correctionStillNeeded = false;
  bool writeFailed = false;
  Session s;
  while (readSession(in, s)) {
    const bool corrected = hasCorrection && s.period == correctedPeriod;
    // Uncorrected sessions of the current period wait for the sync that measures it.
    const bool waiting = !corrected && waitsForClock(s.period, s.epoch, now);
    if (!waiting && commit(s, s.epoch + (corrected ? delta : 0))) {
      written++;
      continue;
    }
    const std::string rec = packSession(s);
    if (!kept.put(rec.data(), rec.size())) {
      writeFailed = true;
      break;
    }
    if (corrected) correctionStillNeeded = true;
    held++;
  }
  if (in.available() != 0 && !writeFailed) LOG_ERR("PEND", "Damaged pending session dropped with the rest of the file");
  in.close();
  bool done = !writeFailed;
  if (done && held > 0) {
    done = kept.commit();
  } else {
    kept.drop();
    if (done) done = Storage.remove(path.c_str());
  }
  if (!done) {
    // The card took no more: the original file stays. Sessions already written from it are
    // written again next time, which beats losing them.
    LOG_ERR("PEND", "Pending sessions not rewritten");
    return;
  }
  if (hasCorrection && !correctionStillNeeded) trustedtime::clearClockCorrection();
  LOG_INF("PEND", "Pending sessions: %d written (shift %lld s), %d held", written, static_cast<long long>(delta), held);
}

}  // namespace pendingsessions
