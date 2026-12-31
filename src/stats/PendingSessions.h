#pragma once

#include <TrustedTime.h>

#include <cstdint>

// Reading sessions recorded while the clock is only an estimate (a board without an RTC after a
// power loss, before SNTP answered). Their day could be wrong, so they wait in a small SD file
// instead of the stats journal and the book's day list. flush() writes them once the first sync
// has measured how far the clock was off, shifted by that much.
namespace pendingsessions {

// Holds one session. False when it was not written.
bool add(int64_t epoch, uint16_t minutes, const char* bookPath, const char* language);

// Writes held sessions into the stats: shifted when their period's correction is known, as they
// are when it never will be (a later power loss started a new period) or after MAX_WAIT_DAYS.
// Sessions of the current estimate period stay held. Call where the stats journal may be written.
void flush();

constexpr int64_t MAX_WAIT_DAYS = 14;

// True while a session stamped at `epoch` by the estimated clock of `period` waits for the sync that measures it.
inline bool waitsForClock(const int64_t period, const int64_t epoch, const int64_t now) {
  return period == trustedtime::estimatePeriod() && now - epoch < MAX_WAIT_DAYS * 86400;
}

}  // namespace pendingsessions
