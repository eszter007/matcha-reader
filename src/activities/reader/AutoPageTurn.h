#pragma once

#include <Arduino.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

// The automatic page turn timer the book and manga readers share. The reader decides what a turn is and
// when input stops it; this keeps the interval and the time of the last turn.
class AutoPageTurn {
 public:
  // Pages per minute for each menu option. Option 0 is Off.
  static constexpr int RATES[] = {1, 1, 3, 6, 12};
  static constexpr size_t OPTION_COUNT = sizeof(RATES) / sizeof(RATES[0]);

  // Starts the timer at the rate of a menu option, or stops it for Off and unknown options.
  // True when it runs.
  bool select(const uint8_t option) {
    if (option == 0 || option >= OPTION_COUNT) {
      active = false;
      return false;
    }
    lastTurnMs = millis();
    intervalMs = (1UL * 60 * 1000) / RATES[option];
    active = true;
    return true;
  }
  void stop() { active = false; }
  bool isActive() const { return active; }
  // 0 before the first select().
  unsigned long pagesPerMinute() const {
    const unsigned long interval = intervalMs;
    return interval == 0 ? 0 : 60 * 1000 / interval;
  }

  // A page was turned or drawn, by hand or by the timer: the next automatic turn is one interval away.
  void noteTurn() { lastTurnMs = millis(); }
  unsigned long msSinceTurn() const { return millis() - lastTurnMs; }
  bool due() const { return active && msSinceTurn() >= intervalMs; }

  // Reading without input must not trip the sleep timeout. `reading`: the page is in front, not a
  // panel or a selection that pauses the timer.
  bool keepsDeviceAwake(const bool reading) const { return active && reading; }

 private:
  // Only the loop task turns pages; the render task also stops the timer and draws its rate.
  unsigned long lastTurnMs = 0;
  std::atomic<unsigned long> intervalMs{0};
  std::atomic<bool> active{false};
};
