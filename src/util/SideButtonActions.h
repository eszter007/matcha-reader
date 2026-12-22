#pragma once

#include <cstdint>

// Persisted indices for the X3/X4 per-button side actions: append without
// reordering existing values. Mirrors CrossPointSettings::SIDE_BUTTON_ACTION.
enum class SideButtonAction : uint8_t {
  Default,
  Sleep,
  PrevPage,
  NextPage,
  Refresh,
  Footnotes,
  WordLookup,
  // "Off": the button does nothing in the reader. Restores what the pre-1.5
  // "Side Button Layout = Disabled" option used to do.
  None,
  CreateClipping,
  SyncStatsClock,
  SyncClock,
  Home,
  Confirm,
  Screenshot,
  Count
};

namespace side_button {

// Clamp a persisted value into range; corrupt saves fall back to Default.
inline uint8_t clampAction(const uint8_t v) {
  return v < static_cast<uint8_t>(SideButtonAction::Count) ? v : static_cast<uint8_t>(SideButtonAction::Default);
}

// Guards a side-button release against input ghosts: a side edge that
// coincides with (or closely follows) front-button activity is not treated as
// a deliberate side press. Subtraction is unsigned, so the millisecond-clock
// wrap is handled.
inline bool loneRelease(const unsigned long nowMs, const unsigned long lastFrontMs,
                        const unsigned long windowMs = 150) {
  return nowMs - lastFrontMs > windowMs;
}

}  // namespace side_button
