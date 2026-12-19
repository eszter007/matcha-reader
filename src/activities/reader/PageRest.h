#pragma once

// Whether the reader rests on a drawn page, as the activity knows it at one moment. Take a new one
// for each idle step: a render can start or end while the step before it runs.
struct PageRest {
  bool layingOut = false;          // a chapter is being laid out
  bool overlayOpen = false;        // a toolbar or panel covers the page
  unsigned long lastRenderMs = 0;  // millis() when the last page was finished, 0 before the first

  bool lastedFor(const unsigned long restMs, const unsigned long nowMs) const {
    return !layingOut && !overlayOpen && lastRenderMs != 0 && nowMs - lastRenderMs >= restMs;
  }
};
