#pragma once

#include <BlePageTurner.h>

// Whether a chapter build may run next to the page turner's radio. A radio that did not stop in
// time, is still stopping, or is still starting holds or is taking the heap the build needs, and
// a build that runs out of memory aborts the firmware (no exceptions). A radio refused for memory
// holds nothing. Where the heap holds the build next to the stack (S31), the radio may stay up.
inline bool chapterBuildMayRun(const bleturner::Status& radio) {
  return radio.buildFitsBeside || (!radio.running && !radio.stopping && !radio.starting);
}

// Asks `ready` until it says yes, sleeping stepMs between asks, and gives up once waitMs has
// passed after the first ask returned (that ask may itself wait: the module's stop takes up to
// 6 s). now and sleep are the host's clock (millis, delay); tests pass their own.
template <typename Ready, typename Now, typename Sleep>
bool waitForBuildRoom(Ready ready, Now now, Sleep sleep, const uint32_t waitMs, const uint32_t stepMs) {
  if (ready()) return true;
  const uint32_t started = now();
  do {
    if (now() - started >= waitMs) return false;
    sleep(stepMs);
  } while (!ready());
  return true;
}

// A horizontal chapter whose background build failed is built only as far as the reader goes, and that
// build stays open between page turns. The radio waits for every open build, so this one is closed while
// the reader rests on a page: its pages are saved and the radio may start.
struct ParkedBuild {
  bool open;           // a chapter build is open
  bool gaveUp;         // no background step will follow for it
  bool radioWaits;     // the radio stopped for a build and was not let go since, or it wants the heap
  bool turnWaiting;    // input is under way, pages turn by themselves, or a turn is queued or not drawn yet
  uint32_t restingMs;  // since the page was drawn
};

// Closing costs a new layout from the chapter's start at the next turn past the saved pages: fast turns on
// the device buttons keep the build open.
inline constexpr uint32_t PARKED_BUILD_REST_MS = 1500;

// The tries left for such a chapter, so the radio and the build do not take turns for ever.
class ParkedBuildPolicy {
 public:
  bool shouldClose(const ParkedBuild& build) const {
    return build.open && build.gaveUp && build.radioWaits && !saveFailed && !build.turnWaiting &&
           build.restingMs >= PARKED_BUILD_REST_MS;
  }
  // The build was closed. pageSaved: the page on screen is among the saved ones. If not, the next draw
  // builds the chapter again, so no other build of this chapter is closed.
  void closed(const bool pageSaved) {
    saveFailed = !pageSaved;
    retryDue = pageSaved && retriesLeft > 0;
  }
  // A turn past the saved pages has stopped the radio again. True: let the background build try the rest of
  // the chapter once more. When it finishes, the radio does not have to stop again in this chapter.
  bool takeRetry() {
    if (!retryDue) return false;
    retryDue = false;
    --retriesLeft;
    return true;
  }

 private:
  static constexpr uint8_t MAX_RETRIES = 2;
  uint8_t retriesLeft = MAX_RETRIES;
  bool retryDue = false;
  bool saveFailed = false;
};
