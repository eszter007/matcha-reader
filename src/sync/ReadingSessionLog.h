#pragma once

#include <cstdint>
#include <string>

class SyncRequest;

// Append-only history of measured reading sessions on the SD card
// (/.crosspoint/reading_sessions.jsonl, one JSON object per line; see docs/file-formats.md).
// Book path and title make the file readable on its own; they are never uploaded.
// The file is never trimmed, so the full history can be uploaded to a new account.
namespace readingSessionLog {

struct Session {
  int64_t start = 0;        // Unix time of the first counted page
  int64_t clockPeriod = 0;  // trustedtime::estimatePeriod() at the start; 0: the clock was right
  uint32_t seconds = 0;     // active reading
  uint16_t startProgressBp = 0;
  uint16_t endProgressBp = 0;
};

// The clock that dates sessions: the one Insights counts its days by. 0 while it is not set.
int64_t clockNow();

bool append(const std::string& document, const std::string& bookPath, const std::string& title, const Session& session);

// Keeps the session of the open book, in place of the copy before. append() removes it.
bool saveOpenSession(const std::string& document, const std::string& bookPath, const std::string& title,
                     const Session& session);

// At boot: logs the session a restart or a power loss cut off, as far as it was saved.
void recoverOpenSession();

// Keeps how far the estimated clock of a period was off, for the sessions it stamped.
// False when it could not be written.
bool recordClockCorrection(int64_t period, int64_t deltaSeconds);

// Uploads sessions the configured account has not acknowledged, oldest first.
// One call sends one batch; the rest follow on later syncs.
bool upload(SyncRequest& sync);

// The same with a connection of its own, made only when the log has something to send, and up to ten
// batches. beforeSleep: one batch, and no connection just to ask about held sessions.
bool upload(bool beforeSleep);

}  // namespace readingSessionLog
