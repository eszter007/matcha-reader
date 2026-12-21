#pragma once

#include <cassert>

// Counts how often it was taken. Taking it twice hangs the device.
class StaticMutex {
 public:
  inline static int taken = 0;
  void lock() {
    assert(!held);
    held = true;
    ++taken;
  }
  void unlock() { held = false; }

 private:
  bool held = false;
};
