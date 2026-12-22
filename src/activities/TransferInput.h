#pragma once

#include <Arduino.h>

#include <cstdint>

#include "MappedInputManager.h"

// Input and repaint pace of a download or unpack that blocks the main loop: its progress callback
// calls poll() and then repaintDue().
class TransferInput {
 public:
  // Set by poll(); the transfer stops at its next chunk.
  bool cancelled = false;
  // Cancelled with the Home gesture: the screen goes Home instead of back to its list.
  bool goHome = false;

  void begin() {
    cancelled = goHome = false;
    restartProgress();
  }
  // The next repaintDue() is true: for each file of a transfer.
  void restartProgress() {
    lastPercent = -1;
    lastRepaintMs = 0;
  }

  // Back cancels on release, so that the list underneath does not get the release as its own Back.
  // Home cancels immediately; other configured actions wait for the next main-loop pass.
  void poll(const MappedInputManager& input) {
    input.update(true);
    if (input.wasReleased(MappedInputManager::Button::Back)) cancelled = true;
    if (input.wasHomeGesture()) cancelled = goHome = true;
  }

  // Each repaint allocates while the TLS client shrinks and grows its ~17.7 KB record buffer; one
  // that lands in that hole ends the transfer with MEMORY_E. Hence so few.
  bool repaintDue(const uint64_t done, const uint64_t total) {
    constexpr int STEP_PERCENT = 5;
    constexpr unsigned long MAX_INTERVAL_MS = 5000;
    const int percent = total > 0 ? static_cast<int>(done * 100 / total) : 0;
    const unsigned long now = millis();
    if (percent < 100 && lastPercent >= 0 && percent < lastPercent + STEP_PERCENT &&
        now - lastRepaintMs < MAX_INTERVAL_MS) {
      return false;
    }
    lastPercent = percent;
    lastRepaintMs = now;
    return true;
  }

 private:
  int lastPercent = -1;
  unsigned long lastRepaintMs = 0;
};
