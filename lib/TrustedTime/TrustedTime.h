#pragma once

#include <cstdint>

// A monotonic floor under the system clock, for loan-expiry enforcement.
//
// The ESP32-C3 keeps time through deep sleep but loses it on power-off, so a
// cold boot starts near epoch 0 and a date-based check would never fire
// offline. Two things lift the clock off that: a battery-backed RTC, seeded
// into the system clock at boot through adopt() — the RTC keeps running
// across power-off, so it is the only real clock while Wi-Fi is down — and
// SNTP whenever Wi-Fi is up. Between those, this module persists the last
// known-good time in NVS (on-flash, not on the removable SD card) and restores
// it into the system clock at boot, so time only ever moves forward across
// power cycles.
//
// The floor can lag real time while the device sits powered off; it can never
// run behind a moment the device has already seen. Enforcement that needs a
// trustworthy "now" uses trustedNow() and fails closed when it returns 0.
namespace trustedtime {

// Restore the persisted floor into the system clock. Call once at boot,
// before anything reads time(). clockWasLost: the clock had stopped (power
// loss) and no RTC set it, so until SNTP answers it is only an estimate.
void init(bool clockWasLost = false);

// True while the clock is an estimate: lost on power-off, not yet synced.
// Survives deep sleep (kept in NVS).
bool clockEstimated();

// After SNTP corrected an estimated clock: the seconds it moved, and the
// estimate period (its start epoch) they apply to. False when none is pending.
bool clockCorrection(int64_t& deltaSecs, int64_t& period);
// The period the clock is estimated in now, 0 when it is not.
int64_t estimatePeriod();
// Forget a correction once the sessions it applies to are written.
void clearClockCorrection();

// Seed the system clock from a battery-backed RTC epoch. Call at boot, before
// init(), so init()'s floor restore can veto a lagging RTC. Deep sleep keeps
// the system clock, so a clock that is already running is never rewound to an
// older RTC reading; ignored when the epoch falls outside the plausible
// 2025-2100 window, runs more than a year ahead of the persisted floor (a chip
// reading that far ahead is faulty, and the floor never lowers again), or
// predates the trusted floor.
// True when it set the clock.
bool adopt(int64_t epoch);

// Persist the floor when the clock advanced past it. Cheap (one NVS read,
// a write only when it moved). Call at sleep entry and after a time sync.
void note();

// Kick off a non-blocking SNTP sync; the sync callback persists the floor.
// Call whenever a Wi-Fi station connection comes up. No-op while running.
void startSync();

// Blocking SNTP sync with a deadline, for callers that need the wall clock
// right now (e.g. progress-sync timestamps). Returns true when synced.
bool syncNow(uint32_t timeoutMs);

// Epoch seconds when the clock is trustworthy (a plausible present-day
// value, restored or synced), else 0. Never earlier than a time already seen
// this boot or restored from the floor, so a backward clock step cannot undo
// an expiry. Callers enforcing a date fail closed on 0.
int64_t trustedNow();

}  // namespace trustedtime
