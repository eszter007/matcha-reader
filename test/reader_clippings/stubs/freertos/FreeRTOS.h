#pragma once

// The code under test never nests its critical sections; the asserts check that.
#include <cassert>

struct portMUX_TYPE {
  bool held = false;
};
#define portMUX_INITIALIZER_UNLOCKED \
  {                                  \
  }
inline void portENTER_CRITICAL(portMUX_TYPE* mux) {
  assert(!mux->held);
  mux->held = true;
}
inline void portEXIT_CRITICAL(portMUX_TYPE* mux) {
  assert(mux->held);
  mux->held = false;
}
