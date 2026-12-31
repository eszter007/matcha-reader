#include "ReadingSessionLog.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <KOReaderCredentialStore.h>
#include <KOReaderSyncClient.h>
#include <Logging.h>
#include <Memory.h>
#include <PersistableStore.h>
#include <TrustedTime.h>
#include <Utf8.h>
#include <esp_mac.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "SyncRequest.h"
#include "stats/PendingSessions.h"
#include "util/StatsDay.h"

namespace {
constexpr char LOG_PATH[] = "/.crosspoint/reading_sessions.jsonl";
// Upload position in the log, kept per account so a new account receives the whole history.
constexpr char STATE_PATH[] = "/.crosspoint/reading_sessions_sync.json";

// The session of the open book, for a restart that never closes it.
constexpr char OPEN_PATH[] = "/.crosspoint/reading_session_open.json";

constexpr size_t BATCH_SIZE = 20;  // server limit per request
// Bounds one sync to 200 sessions when a long history is first uploaded.
constexpr size_t MAX_BATCHES = 10;
// Holds a full request, and the ids the server answers with.
constexpr size_t REQUEST_BYTES = 8 * 1024;
constexpr size_t MAX_LINE = 512;
constexpr int MAX_TITLE_BYTES = 80;

// Server limits; it would refuse a session outside them.
constexpr int64_t MIN_START = 946684800;  // 2000-01-01
constexpr uint32_t MIN_SECONDS = 10;
constexpr uint32_t MAX_SECONDS = 7 * 86400;
constexpr int64_t MAX_FUTURE_SECONDS = 300;
constexpr int DAY_MINUTES = 24 * 60;

struct UploadState {
  size_t offset = 0;  // end of the last line that is done with
  // First session left out because the server cannot place it on the right day; NOTHING_HELD without one.
  static constexpr size_t NOTHING_HELD = SIZE_MAX;
  size_t held = NOTHING_HELD;
  bool dayStarts = false;  // the server takes day_start_minutes
};

// Within what the server accepts.
int clampedOffset(const int minutes) { return std::clamp(minutes, -720, 840); }

// Reads the line that starts at offset, without its newline, and moves offset past it.
// An overlong line comes back empty. Returns false, leaving offset alone, when no
// complete line is left: the end of the log, an unfinished last line, or a read error.
bool readLine(HalFile& file, size_t& offset, char* line, const size_t size) {
  size_t next = offset;
  bool overlong = false;
  while (file.seek(next)) {
    const int got = file.read(line, size - 1);
    if (got <= 0) return false;
    if (const void* newline = memchr(line, '\n', got)) {
      const size_t length = static_cast<const char*>(newline) - line;
      line[overlong ? 0 : length] = '\0';
      offset = next + length + 1;
      return true;
    }
    if (static_cast<size_t>(got) < size - 1) return false;
    overlong = true;
    next += got;
  }
  return false;
}

bool isDocumentId(const char* document) {
  return strlen(document) == 32 && strspn(document, "0123456789abcdefABCDEF") == 32;
}

// Unique per device: every CrossPoint reader reports the same device id to the server.
void formatSessionId(char* out, const size_t size, const int64_t start, const uint8_t* mac) {
  snprintf(out, size, "%lld-%02x%02x%02x%02x%02x%02x", static_cast<long long>(start), mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
}

UploadState loadState(const std::string& account) {
  UploadState state;
  JsonDocument doc;
  if (PersistableStoreBase::readDocFromFile(STATE_PATH, doc) && account == (doc["account"] | "")) {
    state.offset = doc["offset"] | static_cast<size_t>(0);
    state.held = doc["held"] | UploadState::NOTHING_HELD;
    state.dayStarts = doc["day_starts"] | false;
  }
  return state;
}

bool saveState(const std::string& account, const UploadState& state) {
  JsonDocument doc;
  doc["account"] = account;
  doc["offset"] = state.offset;
  if (state.held != UploadState::NOTHING_HELD) doc["held"] = state.held;
  if (state.dayStarts) doc["day_starts"] = true;
  return PersistableStoreBase::writeDocToFile(STATE_PATH, doc);
}

// Adds one object as a line of its own. False when it does not fit in a line or was not written.
bool appendLine(const JsonDocument& doc) {
  // One spare byte in front for a newline that ends an unfinished line already in the log.
  const auto buffer = makeUniqueNoThrow<char[]>(MAX_LINE + 2);
  if (!buffer) {
    LOG_ERR("RSL", "OOM: %u bytes", static_cast<unsigned>(MAX_LINE + 2));
    return false;
  }
  char* line = buffer.get() + 1;
  size_t length = SyncRequest::serialize(doc, line, MAX_LINE);
  if (length == 0) {
    LOG_ERR("RSL", "Reading session does not fit in a line");
    return false;
  }
  line[length++] = '\n';

  Storage.mkdir("/.crosspoint");
  HalFile file = Storage.open(LOG_PATH, O_RDWR | O_CREAT | O_APPEND);
  if (!file) {
    LOG_ERR("RSL", "Failed to open the reading session log");
    return false;
  }
  const size_t sizeBefore = file.size();
  // A power cut can leave an unfinished line, which would swallow this record.
  char last = '\n';
  if (sizeBefore > 0 && file.seek(sizeBefore - 1)) file.read(&last, 1);
  if (last != '\n') {
    *--line = '\n';
    ++length;
  }
  const bool whole = file.write(line, length) == length;
  // A partial line would swallow the next session appended after it.
  if (!whole) file.truncate(sizeBefore);
  // The line reaches the card when the file closes.
  if (file.close() && whole) return true;
  LOG_ERR("RSL", "Failed to append to the reading session log");
  return false;
}

// How far the clock of `period` was off, from a sync just now or from a later line of the log.
bool findClockCorrection(HalFile& file, size_t offset, const int64_t period, char* line, int64_t& delta) {
  int64_t measured = 0;
  if (trustedtime::clockCorrection(delta, measured) && measured == period) return true;
  while (readLine(file, offset, line, MAX_LINE + 1)) {
    if (!strstr(line, "\"est\"")) continue;
    JsonDocument entry;
    if (!SyncRequest::parse(entry, line, strlen(line))) continue;
    const bool samePeriod = (entry["est"] | static_cast<int64_t>(0)) == period;
    if (entry["shift"].is<int64_t>()) {
      if (!samePeriod) continue;
      delta = entry["shift"];
      return true;
    }
    // A correction is written before the first session of the next period.
    if (!samePeriod) return false;
  }
  return false;
}

// True when part of the session lies between midnight and the start of the reading day. Insights counts that
// part towards the day before, which a server without day_start_minutes cannot know.
bool crossesDayStart(const int64_t start, const uint32_t seconds, const int utcOffset, const int dayStart) {
  if (dayStart == 0) return false;
  const int64_t local = (start + utcOffset * 60) % 86400;
  return local < dayStart * 60 || local + seconds > 86400;
}

// Sends the log from state on, at most maxBatches requests.
bool sendSessions(SyncRequest& sync, HalFile& file, const std::string& account, UploadState state,
                  const size_t maxBatches) {
  const std::string url = KOREADER_STORE.getBaseUrl() + "/api/v1/stats/sessions";
  JsonDocument doc;
  if (!state.dayStarts && (state.held != UploadState::NOTHING_HELD || statsday::startOffsetSeconds() != 0)) {
    state.dayStarts = sync.send(url, doc) && (doc["day_starts"] | false);
  }
  if (state.dayStarts && state.held != UploadState::NOTHING_HELD) {
    // The server ignores the sessions in between, which it already holds.
    state.offset = state.held;
    state.held = UploadState::NOTHING_HELD;
  }

  uint8_t mac[6] = {};
  esp_efuse_mac_get_default(mac);
  // On the heap: the loop task's stack is small and TLS runs below this frame.
  const auto lineBuffer = makeUniqueNoThrow<char[]>(MAX_LINE + 1);
  if (!lineBuffer) {
    LOG_ERR("RSL", "OOM: %u bytes", static_cast<unsigned>(MAX_LINE + 1));
    return false;
  }
  char* const line = lineBuffer.get();
  char sessionId[40];
  // Sessions of one period follow each other, so its correction is looked up once.
  int64_t knownPeriod = 0;
  int64_t knownDelta = 0;
  bool deltaKnown = false;

  for (size_t batch = 0; batch < maxBatches; ++batch) {
    // Written straight into the request buffer: every value is a number or checked hex, so nothing needs escaping.
    char* const body = sync.body();
    size_t length = snprintf(body, sync.bodySize(), "{\"device_id\":\"%s\",\"items\":[", KOReaderSyncClient::DEVICE_ID);
    int64_t starts[BATCH_SIZE];
    size_t count = 0;
    bool endOfLog = false;
    UploadState next = state;
    while (count < BATCH_SIZE) {
      const size_t lineStart = next.offset;
      if (!readLine(file, next.offset, line, MAX_LINE + 1)) {
        endOfLog = true;
        break;
      }
      JsonDocument entry;
      if (!SyncRequest::parse(entry, line, strlen(line))) continue;
      const char* document = entry["doc"] | "";
      int64_t start = entry["start"] | static_cast<int64_t>(0);
      const uint32_t seconds = entry["secs"] | static_cast<uint32_t>(0);
      if (!isDocumentId(document) || start < MIN_START || seconds < MIN_SECONDS || seconds > MAX_SECONDS) continue;
      int utcOffset = clampedOffset(entry["tz"] | 0);
      const int dayStart = std::clamp(entry["day"] | 0, 0, DAY_MINUTES - 1);

      const int64_t now = readingSessionLog::clockNow();  // a sync in the background can set the clock
      const int64_t period = entry["est"] | static_cast<int64_t>(0);
      if (period != 0) {
        // Asked before the search: a sync that ends in between has its correction found next time.
        const bool waits = pendingsessions::waitsForClock(period, start, now);
        if (period != knownPeriod) {
          knownPeriod = period;
          deltaKnown = findClockCorrection(file, next.offset, period, line, knownDelta);
        }
        if (deltaKnown) {
          start += knownDelta;
          utcOffset = clampedOffset(statsday::utcOffsetMinutes(static_cast<time_t>(start)));
        } else if (waits) {
          // Its day is not known until a sync measures the clock. Insights holds its minutes back as well.
          next.offset = lineStart;
          endOfLog = true;
          break;
        }
      }
      if (now > 0 && start + seconds > now + MAX_FUTURE_SECONDS) {
        // Measured with a wrong clock: it stays in the log only. An estimated clock may be the wrong one itself.
        if (trustedtime::estimatePeriod() == 0) continue;
        next.offset = lineStart;
        endOfLog = true;
        break;
      }
      if (std::find(starts, starts + count, start) != starts + count) {
        continue;
      }
      if (!next.dayStarts && crossesDayStart(start, seconds, utcOffset, dayStart)) {
        next.held = std::min(next.held, lineStart);
        continue;
      }
      formatSessionId(sessionId, sizeof(sessionId), start, mac);
      length += snprintf(body + length, sync.bodySize() - length,
                         "%s{\"session_id\":\"%s\",\"document\":\"%s\",\"started_at\":%lld,\"ended_at\":%lld,"
                         "\"seconds\":%lu,\"utc_offset_minutes\":%d",
                         count ? "," : "", sessionId, document, static_cast<long long>(start),
                         static_cast<long long>(start + seconds), static_cast<unsigned long>(seconds), utcOffset);
      if (dayStart != 0) {
        length += snprintf(body + length, sync.bodySize() - length, ",\"day_start_minutes\":%d", dayStart);
      }
      length += snprintf(body + length, sync.bodySize() - length, "}");
      starts[count++] = start;
    }

    if (count > 0) {
      // Read as the batch is sent, so the server can compare the clock with real time and move the
      // sessions back when it runs fast.
      const int64_t deviceTime = readingSessionLog::clockNow();
      length += deviceTime > 0 ? snprintf(body + length, sync.bodySize() - length, "],\"device_time\":%lld}",
                                          static_cast<long long>(deviceTime))
                               : snprintf(body + length, sync.bodySize() - length, "]}");
      if (!sync.sendBody(url, length, doc)) return false;
      // The server lists what it stored; an older server answers 200 without storing anything.
      const JsonArrayConst accepted = doc["accepted_session_ids"].as<JsonArrayConst>();
      for (size_t i = 0; i < count; ++i) {
        formatSessionId(sessionId, sizeof(sessionId), starts[i], mac);
        bool stored = false;
        for (const JsonVariantConst id : accepted) stored = stored || strcmp(id | "", sessionId) == 0;
        if (!stored) {
          LOG_ERR("RSL", "Server did not acknowledge reading sessions");
          return false;
        }
      }
    }
    const bool moved = next.offset != state.offset;
    state = next;
    if (moved && !saveState(account, state)) return false;
    if (endOfLog) break;
  }
  return true;
}

// Opens the log and loads where its upload stands. False when there is no log to read.
bool openForUpload(HalFile& file, const std::string& account, UploadState& state) {
  if (!Storage.exists(LOG_PATH)) return false;
  file = Storage.open(LOG_PATH);
  if (!file) {
    LOG_ERR("RSL", "Failed to open the reading session log");
    return false;
  }
  state = loadState(account);
  // A log that shrank was replaced; start over. The server ignores sessions it already holds.
  if (state.offset > file.size()) state = UploadState{};
  return true;
}
}  // namespace

int64_t readingSessionLog::clockNow() {
  return trustedtime::trustedNow() == 0 ? 0 : static_cast<int64_t>(time(nullptr));
}

namespace {
// The last correction since boot, for a session of its period that a reader still holds.
int64_t correctedPeriod = 0;
int64_t correctedBy = 0;

bool describe(JsonDocument& doc, const std::string& document, const std::string& bookPath, const std::string& title,
              readingSessionLog::Session session) {
  if (!isDocumentId(document.c_str())) {
    LOG_ERR("RSL", "Reading session not logged: no document id");
    return false;
  }
  if (session.clockPeriod != 0 && session.clockPeriod == correctedPeriod) {
    session.start += correctedBy;
    session.clockPeriod = 0;
  }
  doc["doc"] = document;
  doc["start"] = session.start;
  doc["secs"] = session.seconds;
  doc["tz"] = clampedOffset(statsday::utcOffsetMinutes(static_cast<time_t>(session.start)));
  doc["from"] = session.startProgressBp;
  doc["to"] = session.endProgressBp;
  if (const int dayStart = statsday::startOffsetSeconds() / 60) doc["day"] = dayStart;
  if (session.clockPeriod != 0) doc["est"] = session.clockPeriod;
  doc["title"] = title.substr(0, utf8SafeTruncateBuffer(title.data(), std::min<int>(title.size(), MAX_TITLE_BYTES)));
  doc["path"] = bookPath;
  // upload() skips lines longer than its buffer, so a very long path is left out.
  if (measureJson(doc) >= MAX_LINE) doc.remove("path");
  return true;
}
}  // namespace

bool readingSessionLog::append(const std::string& document, const std::string& bookPath, const std::string& title,
                               const Session& session) {
  JsonDocument doc;
  if (!describe(doc, document, bookPath, title, session) || !appendLine(doc)) return false;
  if (Storage.exists(OPEN_PATH)) Storage.remove(OPEN_PATH);
  return true;
}

bool readingSessionLog::saveOpenSession(const std::string& document, const std::string& bookPath,
                                        const std::string& title, const Session& session) {
  JsonDocument doc;
  return describe(doc, document, bookPath, title, session) && PersistableStoreBase::writeDocToFile(OPEN_PATH, doc);
}

void readingSessionLog::recoverOpenSession() {
  if (!Storage.exists(OPEN_PATH)) return;
  JsonDocument doc;
  // A copy that cannot be read now stays for the next boot.
  const auto read = PersistableStoreBase::readDoc(OPEN_PATH, doc);
  if (read == PersistableStoreBase::ReadResult::Unreadable) return;
  if (read == PersistableStoreBase::ReadResult::Ok && !appendLine(doc)) return;
  Storage.remove(OPEN_PATH);
  LOG_INF("RSL", "Logged the session a restart cut off");
}

bool readingSessionLog::recordClockCorrection(const int64_t period, const int64_t deltaSeconds) {
  correctedPeriod = period;
  correctedBy = deltaSeconds;
  if (!Storage.exists(LOG_PATH)) return true;
  JsonDocument doc;
  doc["est"] = period;
  doc["shift"] = deltaSeconds;
  return appendLine(doc);
}

bool readingSessionLog::upload(SyncRequest& sync) {
  HalFile file;
  UploadState state;
  const std::string account = SyncRequest::account();
  if (!openForUpload(file, account, state) || state.offset == file.size()) return true;
  return sendSessions(sync, file, account, state, 1);
}

bool readingSessionLog::upload(const bool beforeSleep) {
  HalFile file;
  UploadState state;
  const std::string account = SyncRequest::account();
  if (!openForUpload(file, account, state)) return true;
  if (state.offset == file.size() && (beforeSleep || state.held == UploadState::NOTHING_HELD)) return true;
  SyncRequest sync(REQUEST_BYTES);
  return sync.ready() && sendSessions(sync, file, account, state, beforeSleep ? 1 : MAX_BATCHES);
}
