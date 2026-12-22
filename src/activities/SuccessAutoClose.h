#pragma once

#include <Arduino.h>

#include <cstdint>

#include "MappedInputManager.h"

// Success screens after a download, install or sync close by themselves after this long.
inline constexpr unsigned long SUCCESS_AUTO_CLOSE_MS = 2000;

// shownAt is millis() when the success screen appeared, 0 while none is shown.
inline bool successScreenExpired(const unsigned long shownAt) {
  return shownAt != 0 && millis() - shownAt >= SUCCESS_AUTO_CLOSE_MS;
}

enum class ResultKeys : uint8_t { Back, BackOrConfirm };

// True once the user closes a success or failure screen with a button or a tap, or it closes by
// itself. Buttons act on release: after a press the screen underneath would get the release and
// act on it too. A button held when the time is up closes the screen when it is let go.
// successAt is millis() when a success screen appeared, 0 for a screen that waits for the user.
inline bool resultScreenClosed(const MappedInputManager& input, const ResultKeys keys,
                               const unsigned long successAt = 0) {
  using Button = MappedInputManager::Button;
  if (input.wasReleased(Button::Back)) return true;
  if (keys == ResultKeys::BackOrConfirm && input.wasReleased(Button::Confirm)) return true;
  int x = 0;
  int y = 0;
  if (input.wasScreenTapped(x, y)) return true;
  return successScreenExpired(successAt) && !input.isPressed(Button::Back) && !input.isPressed(Button::Confirm);
}
