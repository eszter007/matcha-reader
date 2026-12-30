#pragma once

#include <HalGPIO.h>

#include <array>

#include "util/HomeButtonInput.h"
#include "util/PowerButtonClickInput.h"
#include "util/PowerButtonInput.h"
#include "util/RemoteButtonInput.h"
#include "util/SideButtonActions.h"

class GfxRenderer;
namespace freeink {
namespace ui {
enum class ScreenEdge : uint8_t;
}
}  // namespace freeink

class MappedInputManager {
 public:
  // A touch is reported as pressed (and its row or key highlighted) once held
  // this long. A gray UI frame takes about 0.4 s and a highlight drawn first
  // delays what the tap opens or types, so there a quick tap is not reported
  // as pressed at all and draws only its result.
  static const unsigned long TOUCH_DOWN_SELECT_DELAY_MS;

  enum class Button {
    Back,
    Confirm,
    Left,
    Right,
    Up,
    Down,
    Power,
    PageBack,
    PageForward,
    NavNext,
    NavPrevious,
    ScreenLeft,
    ScreenRight,
    ScreenUp,
    ScreenDown
  };
  enum class SwipeDir { None, Left, Right, Up, Down };

  struct Labels {
    const char* btn1;
    const char* btn2;
    const char* btn3;
    const char* btn4;
  };

  MappedInputManager(HalGPIO& gpio, const GfxRenderer& renderer) : gpio(gpio), renderer(renderer) {}

  // Blocking transfer loops pump physical input themselves. Defer configured
  // Home-key actions so the next main-loop pass can dispatch them, while the
  // current action remains available for immediate Home cancellation.
  void update(bool deferHomeButtonAction = false) const;
  // Touch boards draw a button cursor (list row, bottom bar slot) only while buttons are in use:
  // a button press shows it, a touch hides it again. Always true on boards without touch.
  static bool buttonCursorShown();
  bool powerSleepClick() const { return powerSleepFrame; }
  bool wasPowerSingleClick() const {
    return powerSingleClickFrame || (wasReleased(Button::Power) && wasShortPowerReleased());
  }
  void resetPowerButtonInput() const {
    powerButtonClickInput.reset();
    powerSingleClickFrame = false;
    powerBackFrame = false;
    powerSleepFrame = false;
    deferredPowerSleepFrame = false;
  }
  // A power click bound to this SHORT_PWRBTN action fired this frame: a single or double click on
  // the X4 Pro once its click window closes, a short release elsewhere (Down not also released).
  bool wasPowerAction(uint8_t action) const;
  bool isPowerHeld() const {
#ifdef SIMULATOR
    return gpio.isPressed(HalGPIO::BTN_POWER);
#else
    return gpio.isPressed(HalGPIO::BTN_POWER) || gpio.isPowerButtonPhysicallyPressed();
#endif
  }
  void beginPowerInput(bool suppressHold, bool held) {
    powerButtonInput.begin(suppressHold, held);
    resetPowerButtonInput();
  }
  bool wasShortPowerReleased() const {
    return gpio.wasReleased(HalGPIO::BTN_POWER) && powerButtonInput.wasShortReleased();
  }
  bool powerSleepRequested() const { return powerButtonInput.shouldSleep(); }
  bool wasPowerReleaseConsumed() const { return powerButtonInput.wasReleaseConsumed(); }
  void consumePowerGesture() const {
    powerButtonInput.consume();
    resetPowerButtonInput();
  }
  bool suppressPowerAfterRestart() const { return isPowerHeld() && powerButtonInput.suppressesHold(); }
  bool injectRemoteClick(RemoteButton button);
  bool hasRemoteClick() const { return remoteInput.button != RemoteButton::None; }
  bool wasPressed(Button button) const;
  bool wasReleased(Button button) const;
  // One-shot threshold event while the button is down; consumes its release.
  bool wasLongPressed(Button button, unsigned long thresholdMs) const;
  // A front button as it goes down (its release is consumed), or one click of a source that is not that button,
  // such as the power button set to Confirm or Back, or a remote.
  bool wasClickedAtOnce(Button button) const;
  bool consumeSuppressedRelease() const;
  // For a screen opened by a button press: that button's release is not input for it.
  void suppressHeldButtons() const { suppressNextRelease(pressedRawButtons()); }
  bool isPressed(Button button) const;
  // cppcheck-suppress knownConditionTrueFalse ; constant only on boards without touch
  bool hasTouch() const { return gpio.hasTouch(); }
  // Ownership changed: queued touches must not activate the incoming screen.
  void discardBufferedTouch() const;
  bool wasScreenTapped(int& x, int& y) const;
  // Immediate press edge for drag handles, without the row-selection dwell.
  bool wasScreenTouchPressed(int& x, int& y) const;
  bool wasScreenTouchDown(int& x, int& y) const;
  // One-shot long-press from the SDK touch classifier, fired WHILE the finger
  // is still down (stationary contact held past the SDK threshold). Consuming
  // it suppresses the remainder of the contact — its continued hold and its
  // release edge — so the ensuing finger lift can't also tap-dismiss the popup
  // the long-press opened. The SDK owns that latch and self-clears it once the
  // contact ends.
  bool wasScreenLongPress(int& x, int& y) const;
  // Two-finger pinch on release (multi-touch boards): scale < 1 in, > 1 out.
  bool wasPinch(float& scale) const { return gpio.wasPinch(scale); }
  bool isScreenTouchHeld(int& x, int& y) const;
  // Raw release edge, also true when the contact ended in a swipe or drag-off
  // (which wasScreenTapped never reports). InputSnapshot builders forward it
  // off-target so FreeInkUI routing clears its pressed-element state.
  bool wasScreenTouchReleased() const;
  // Ignores the rest of the current contact: its hold, tap, swipe and release.
  void suppressTouchContact() const;
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  // What activities see of a contact that a global gesture has taken over:
  // one release frame with no tap, then nothing.
  enum class TouchView : uint8_t { Live, Released, Hidden };
  void setTouchView(TouchView view) const { touchView = view; }
#endif

  // Combined touch interaction for a band of equal rows with caller-supplied
  // geometry — the shared hit-test for lists the theme helpers above do not
  // cover (custom row heights, option prompts, menus). Down = a held
  // tap-candidate is on a row (update the selection highlight); Tap = a tap
  // released on one (activate). rowHeight limits the hit to the top rowHeight
  // px of each step (0 = the full step, no gap band).
  enum class RowTouch : uint8_t { None, Down, Tap };
  RowTouch rowTouch(int& row, int top, int rowStep, int rowCount, int xStart = 0, int xEnd = INT32_MAX,
                    int rowHeight = 0) const;
  // Horizontal variant for side-by-side button pairs (confirmation prompts).
  RowTouch colTouch(int& col, int left, int colStep, int colCount, int yStart, int yEnd, int colWidth = 0) const;

  SwipeDir wasSwipe(int* startX = nullptr, int* startY = nullptr) const;
  // Back = left-to-right swipe anchored at the left edge. Public so swipe-mode
  // page turns (reader) can exclude it from a plain SwipeDir::Right.
  bool wasBackGesture() const;
  // Home-key boards use a short Home-key tap to exit; their bottom-edge swipe
  // is intentionally unused. Other boards retain the bottom-edge Home gesture.
  // The reader menu remains on its existing top-edge gesture and middle tap.
  bool wasHomeGesture() const;
  // Configured one-frame action, independent of the gesture that triggered it.
  HomeButtonAction homeButtonAction() const { return homeAction; }
  void resetHomeButtonInput() const {
    homeButtonInput.reset();
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    shortcutButtonInput.reset();
#endif
    deferredHomeAction = HomeButtonAction::Ignore;
  }
  bool wasMenuGesture() const;
  // Capacitive page keys (the Metalio cover keys) arrive as the side Up/Down bits, so Button-based
  // code cannot tell them from the side keys. prevPage picks the key the reader turns back with;
  // onRelease picks the edge.
  bool wasCoverPageKey(bool prevPage, bool onRelease) const;
  // Bottom-edge up-swipe as the reader-menu gesture (the menuSwipeUp setting).
  // Only meaningful on home-key boards, where Home lives on the key and the
  // bottom edge is free; elsewhere the same swipe is the Home gesture and this
  // returns false.
  bool wasReaderMenuSwipeUp() const;
  // Top-edge down-swipe opens the control center on touch boards.
  // ActivityManager consumes it before activity input.
  bool wasLightPanelGesture() const;
  bool wasAnyPressed() const;
  // True when a side-button edge right now is plausibly deliberate: no front
  // (group-1) button press, hold, or release within the ghost window. A front
  // press can echo onto the side pin, and the echo can lag the real release.
  bool sideReleaseAlone() const;
  // True when the X3/X4 side button bound to `action` fired a deliberate release this tick.
  // The single entry point for every custom side action -- readers, word lookup and main's
  // Sleep/Refresh all ask this, so the power/ghost guards cannot drift apart between them.
  bool sideActionFired(uint8_t action) const;
  // Reader context. While set, a side button carrying a custom action stops answering to the
  // shared logical names (Up/Down and everything that resolves to them). Set from the main loop,
  // so leaving the reader restores ordinary list navigation on both side buttons.
  void setSideActionsActive(const bool active) const { sideActionsActive = active; }
  // Power + Up or Power + Down carrying a reader action or Confirm: sideActionFired(action), or Confirm
  // itself, answers true until the main loop clears it after the next activity tick, which runs only
  // once the combination is released.
  void setComboAction(const uint8_t action) const { comboAction = action; }
  void clearComboAction() const { comboAction = static_cast<uint8_t>(SideButtonAction::None); }
  // See HalGPIO::anyButtonDownRaw() -- for cancelling long background work.
  bool anyButtonDownRaw() const { return gpio.anyButtonDownRaw(); }
  // A touch edge this frame, including the capacitive Home key (not counted by wasAnyPressed()).
  bool wasTouchActivity() const { return gpio.wasTouchActivity(); }
  bool wasAnyReleased() const;
  unsigned long getHeldTime() const;
  // The screen-direction pair that currently lands on the two FRONT direction buttons: left/right
  // in portrait and inverted, up/down in either landscape (the rotation puts the horizontal pair on
  // the side buttons there). Lets a caller bind "the front pair" without naming physical buttons --
  // and without stealing the side buttons, whose page-turn role the user can disable separately.
  Button frontPairPrevious() const;
  Button frontPairNext() const;
  // Same, resolved against an explicit orientation instead of the live one. For a viewer that
  // rotates the DISPLAY to fit its content (the manga reader turns a panel 90 degrees when its
  // aspect does not match the screen): that rotation is a content transform, not the reader
  // picking the device up differently, so input must not follow it. These return an already-
  // RESOLVED logical button rather than a Screen* direction -- see the definitions.
  Button frontPairPrevious(uint8_t orientation) const;
  Button frontPairNext(uint8_t orientation) const;

  Labels mapLabels(const char* back, const char* confirm, const char* previous, const char* next) const;
  // Maps four screen-direction labels onto the two physical front-button roles
  // using the same live-orientation transform as ScreenLeft/Right/Up/Down.
  Labels mapDirectionalLabels(const char* back, const char* confirm, const char* left, const char* right,
                              const char* up, const char* down) const;
  // Raw front button indices from left to right on the device.
  static std::array<uint8_t, 4> frontButtonsInPhysicalOrder();
  // Returns the raw front button index that was pressed this frame (or -1 if none).
  int getPressedFrontButton() const;

  // True when the control axis is flipped relative to the physical buttons: always on touch boards,
  // or when button-only boards opt in, while the screen is currently INVERTED / LANDSCAPE_CCW.
  [[nodiscard]] bool isNavDirectionSwapped() const;

 private:
  HalGPIO& gpio;
  // Logical-to-physical button mapping depends on what the user is actually looking at: when the
  // screen is rendered rotated, the directional buttons must flip to match. The renderer is the only
  // authority on the *live* orientation (the reader rotates it and restores portrait on exit), so we
  // read it here instead of CrossPointSettings.orientation, which is just the persisted reader
  // preference and stays "rotated" even while portrait UI like home/settings is on screen.
  const GfxRenderer& renderer;

  Button mapScreenDirection(Button button) const;
  Button mapScreenDirectionFor(Button button, uint8_t orientation) const;
  bool frontPairIsVerticalFor(uint8_t orientation) const;
  Labels mapFrontLabels(const char* back, const char* confirm, const char* left, const char* right) const;
  bool frontPairIsVertical() const;
  bool mapButton(Button button, bool (HalGPIO::*fn)(uint8_t) const) const;
  // SDK edge classification (fui::edgeSwipe) + the shared decode/held-time
  // bookkeeping; the wrappers below give each edge its board meaning.
  bool wasEdgeSwipe(freeink::ui::ScreenEdge edge) const;
  bool wasTopEdgeDownSwipe() const;
  bool wasBottomEdgeUpSwipe() const;
  // Fetch the pending swipe (if any) and map both endpoints to logical screen coords
  bool decodeSwipe(int& sx, int& sy, int& ex, int& ey) const;
  bool wasPowerConfirmClick() const;
  void rememberTouchHeldTime() const;
  // Bitmask of HalGPIO button indices, not of Button values -- see pressedRawButtons().
  uint16_t pressedRawButtons() const;
  void suppressNextRelease(uint16_t rawButtons) const;

  // Last millis() with front-button activity (press, hold, or release). Stamped
  // in update(); sideReleaseAlone() reads it. Starts "long ago" so a side edge
  // in the first milliseconds after boot is not misread as a ghost.
  static constexpr unsigned long SIDE_GHOST_WINDOW_MS = 150;
  mutable unsigned long lastFrontActivityMs = static_cast<unsigned long>(-1000);
  static inline bool buttonsInUse = false;
  mutable bool sideActionsActive = false;
  mutable uint8_t comboAction = static_cast<uint8_t>(SideButtonAction::None);
  bool sideRoleSuppressed(uint8_t physical) const;
  bool wasConfirmAction() const;  // the Home key, a power click or a Power combination set to Confirm
  mutable RemoteButtonInput remoteInput;
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  mutable TouchView touchView = TouchView::Live;
#endif
  mutable HomeButtonInput homeButtonInput;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Metalio E-Ink4-Plus side shortcut key (BOOT, read as BTN_CONFIRM).
  mutable HomeButtonInput shortcutButtonInput;
  mutable bool shortcutLongFired = false;
  mutable unsigned long shortcutPressedAt = 0;
#endif
  mutable PowerButtonInput powerButtonInput;
  mutable PowerButtonClickInput powerButtonClickInput;
  mutable bool powerSingleClickFrame = false;
  // Power click mapped to Back (PWR_BACK); reported as Button::Back.
  mutable bool powerBackFrame = false;
  mutable bool powerSleepFrame = false;
  mutable bool deferredPowerSleepFrame = false;
  mutable uint8_t powerClickAction = 0;  // SHORT_PWRBTN value classified this frame
  mutable HomeButtonAction homeAction = HomeButtonAction::Ignore;
  mutable HomeButtonAction deferredHomeAction = HomeButtonAction::Ignore;
  mutable bool touchHeldOverrideValid = false;
  mutable unsigned long touchHeldOverrideMs = 0;
  mutable unsigned long touchHeldOverrideAt = 0;
  // Both are masks of PHYSICAL HalGPIO button indices. A hold keeps its identity across an action
  // that remaps the logical buttons (orientation change), which a logical mask cannot.
  mutable uint16_t longPressFiredButtons = 0;
  mutable uint16_t suppressedReleaseButtons = 0;
};
