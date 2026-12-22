#pragma once

#include <cassert>
#include <cstdint>

struct EspHostStub {
  void restart() {}
};
inline EspHostStub ESP;
inline unsigned long millis() { return 0; }
