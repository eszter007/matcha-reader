#pragma once

#include <algorithm>
#include <cstdint>

#include "ChapterBuildGate.h"

// How far a horizontal chapter is laid out and when its background build runs: what failed so far, pauses
// for heap, and builds closed for the Bluetooth radio. It decides only; the reader builds, suspends and
// drops the Section. `spine` is the chapter on screen. The caller holds the render lock.
// The main loop also reads paused() and backgroundFailedIn() without it: a stale answer costs one pass.
class SectionBuildPolicy {
 public:
  // Pages laid out per step where the reader waits for them. A background step lays out fewer.
  static constexpr int PAGES_PER_CHUNK = 8;

  // A Section was created: a fresh chance for everything that failed in the one before, but not for a
  // chapter that failed (see forget()).
  void opened() {
    startFailed = false;
    aheadFailed = false;
    stallRestartsLeft = MAX_STALL_RESTARTS;
    suspended();
  }
  // The build was suspended. The next one does not inherit its pause.
  void suspended() {
    pausedSinceMs = 0;
    releasedInPause = false;
  }
  // After a layout change or a move to another place every kind of build may be tried again.
  void forget() {
    backgroundFailedSpine = -1;
    openingFailedSpine = -1;
    parked = {};
  }

  // The start of an extension build failed: it is not tried again on every tick. The extension that a turn
  // past the saved pages waits for is still tried.
  void extensionStartFailed() { startFailed = true; }
  // A background build failed. The error would likely recur, so the chapter is then built only as far as the
  // reader goes; pages from earlier build steps stay readable.
  void backgroundFailed(const int spine) { backgroundFailedSpine = spine; }
  bool backgroundFailedIn(const int spine) const { return spine == backgroundFailedSpine; }
  // The build up to the first page to show failed. The next ones lay out no page behind it, but the
  // background build still runs.
  void openingFailed(const int spine) { openingFailedSpine = spine; }
  // Laying out pages ahead failed: from now on only the page asked for.
  void lookAheadFailed(const int spine) {
    aheadFailed = true;
    backgroundFailedSpine = spine;
  }
  bool mayLookAhead() const { return !aheadFailed; }
  // No build starts by itself: only a turn past the saved pages lays out more.
  bool givenUp(const int spine) const { return startFailed || backgroundFailedIn(spine); }
  // Pages for one step towards `page`, with `pageCount` laid out: after a failure not one more than needed.
  int pagesPerStep(const int spine, const int page, const int pageCount) const {
    if (!givenUp(spine) && spine != openingFailedSpine) return PAGES_PER_CHUNK;
    return std::clamp(page + 1 - pageCount, 1, PAGES_PER_CHUNK);
  }

  // Before a background step: once per pause, the caller releases its caches and measures the heap again.
  bool takeRelease(const bool heapLow) {
    if (!heapLow || releasedInPause) return false;
    releasedInPause = true;
    return true;
  }
  // Whether the step may run. A low heap pauses the build: page turns free some between them.
  bool mayRun(const bool heapLow, const uint32_t nowMs) {
    heapPaused = heapLow;
    if (!heapLow) {
      suspended();
    } else if (pausedSinceMs == 0) {
      pausedSinceMs = nowMs;
    }
    return !heapLow;
  }
  // True while a low heap pauses the build, which then does no work: the main loop need not spin for it.
  // Read there without the lock; a stale answer costs at most one loop pass.
  bool paused() const { return heapPaused; }
  // A pause this long, caches already released, means the build's own context holds the heap below the
  // floors and no step will ever run: suspend it (its pages stay) instead of holding it.
  bool stalled(const uint32_t nowMs) const { return nowMs - pausedSinceMs >= STALL_MS; }
  // It was suspended for that. Not a failure: it may start again once the heap recovers, a bounded number
  // of times, so a build that keeps stalling stops retrying.
  void suspendedForStall() {
    if (stallRestartsLeft > 0) {
      --stallRestartsLeft;
    } else {
      startFailed = true;
    }
    heapPaused = false;
  }

  bool shouldClose(const ParkedBuild& build) const { return parked.shouldClose(build); }
  // A build was closed for the radio (see ParkedBuildPolicy::closed()). The next layout starts from the
  // beginning: it may lay out pages ahead again, or every turn costs one.
  void closed(const bool pageSaved) {
    parked.closed(pageSaved);
    aheadFailed = false;
  }
  // The reader went past the saved pages of a chapter whose background build failed. True: it may try the
  // rest once more.
  bool takeRetry(const int spine) {
    if (!backgroundFailedIn(spine) || !parked.takeRetry()) return false;
    backgroundFailedSpine = -1;
    return true;
  }

 private:
  static constexpr uint8_t MAX_STALL_RESTARTS = 2;
  static constexpr uint32_t STALL_MS = 3000;

  bool startFailed = false;
  bool aheadFailed = false;
  bool heapPaused = false;
  bool releasedInPause = false;
  uint8_t stallRestartsLeft = 0;
  uint32_t pausedSinceMs = 0;  // 0: not paused
  int backgroundFailedSpine = -1;
  int openingFailedSpine = -1;
  ParkedBuildPolicy parked;
};
