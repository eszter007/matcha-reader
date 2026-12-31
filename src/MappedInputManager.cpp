#include "MappedInputManager.h"

#include <BoardConfig.h>
#include <FreeInkUICore.h>
#include <GfxRenderer.h>
#include <HalHaptics.h>

#include <algorithm>
#include <cstdlib>

#include "CrossPointSettings.h"
#include "components/HeaderBackTapTarget.h"
#include "components/UITheme.h"
#include "util/SideButtonActions.h"

namespace {
// Same threshold as the vendor firmware's BOOT key (BOARD_BOOT_LONG_PRESS_MS).
constexpr unsigned long SHORTCUT_BUTTON_LONG_PRESS_MS = 500;
}  // namespace

namespace fui = freeink::ui;

const unsigned long MappedInputManager::TOUCH_DOWN_SELECT_DELAY_MS = CROSSPOINT_GRAY_UI ? 240 : 90;

void MappedInputManager::discardBufferedTouch() const {
#if FREEINK_DEVICE_METALIO_EINK4 || FREEINK_DEVICE_METALIO_EINK4_PLUS
  gpio.discardBufferedTouch();
  resetHomeButtonInput();
  touchHeldOverrideValid = false;
#endif
}

void MappedInputManager::update(const bool deferHomeButtonAction) const {
  remoteInput.reset();
  gpio.update();
  const bool powerHeld = gpio.isPressed(HalGPIO::BTN_POWER);
  const bool powerReleased = gpio.wasReleased(HalGPIO::BTN_POWER);
  const bool sharedConfirmRelease =
      BoardConfig::ACTIVE.inputStyle == BoardConfig::InputStyle::DigitalConfirmPowerHold &&
      gpio.wasReleased(HalGPIO::BTN_CONFIRM);
  // Shared keys are physically held before the SDK emits logical Power.
  powerButtonInput.update(isPowerHeld(), powerReleased || sharedConfirmRelease,
                          (powerHeld || powerReleased) ? gpio.getPowerButtonHeldTime() : 0,
                          SETTINGS.getPowerButtonDuration());
  // Any front-button press, hold, or release restarts the ghost window that
  // sideReleaseAlone() enforces for custom side-button actions.
  if (gpio.isPressed(HalGPIO::BTN_BACK) || gpio.isPressed(HalGPIO::BTN_CONFIRM) || gpio.isPressed(HalGPIO::BTN_LEFT) ||
      gpio.isPressed(HalGPIO::BTN_RIGHT) || gpio.wasReleased(HalGPIO::BTN_BACK) ||
      gpio.wasReleased(HalGPIO::BTN_CONFIRM) || gpio.wasReleased(HalGPIO::BTN_LEFT) ||
      gpio.wasReleased(HalGPIO::BTN_RIGHT)) {
    lastFrontActivityMs = millis();
  }
  // Touch first: a board that synthesizes Confirm from a tap reports both in one frame.
  if (gpio.wasTouchActivity()) {
    buttonsInUse = false;
  } else if (gpio.wasAnyPressed()) {
    buttonsInUse = true;
  }
  const bool pagePressed =
      SETTINGS.vibration == CrossPointSettings::VIBRATION_TOUCH_PAGE && gpio.wasCapacitivePagePressed();
  HalHaptics::feedback(SETTINGS.vibration != CrossPointSettings::VIBRATION_OFF, pagePressed, SETTINGS.hapticIntensity);
  homeAction = HomeButtonAction::Ignore;
  if (gpio.hasHomeKey()) {
    homeAction = homeButtonInput.update(gpio.touchFrameTime(), gpio.wasHomeKeyTapped(), gpio.wasHomeKeyLongPressed(),
                                        wasSwipe() != SwipeDir::None, gpio.wasHomeKeyPressed(),
                                        static_cast<HomeButtonAction>(SETTINGS.homeButtonTapAction),
                                        static_cast<HomeButtonAction>(SETTINGS.homeButtonDoubleTapAction),
                                        static_cast<HomeButtonAction>(SETTINGS.homeButtonLongPressAction));
    if (gpio.wasHomeKeyLongPressed() && homeAction != HomeButtonAction::Ignore) {
      HalHaptics::longPress(SETTINGS.vibration != CrossPointSettings::VIBRATION_OFF, SETTINGS.hapticIntensity);
    } else if (homeAction != HomeButtonAction::Ignore) {
      HalHaptics::feedback(SETTINGS.vibration != CrossPointSettings::VIBRATION_OFF, true, SETTINGS.hapticIntensity);
    }
  }
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  {
    // The shortcut key runs the actions chosen for it, like the Home key.
    const bool down = gpio.isPressed(HalGPIO::BTN_CONFIRM);
    // Timed here: the SDK's held time starts at the first key of a chord.
    if (gpio.wasPressed(HalGPIO::BTN_CONFIRM)) shortcutPressedAt = millis();
    const bool held = down && !shortcutLongFired && millis() - shortcutPressedAt >= SHORTCUT_BUTTON_LONG_PRESS_MS;
    if (held) shortcutLongFired = true;
    const bool tapped = gpio.wasReleased(HalGPIO::BTN_CONFIRM) && !shortcutLongFired;
    if (!down) shortcutLongFired = false;
    const auto shortcutAction =
        shortcutButtonInput.update(millis(), tapped, held, false, gpio.wasPressed(HalGPIO::BTN_CONFIRM),
                                   static_cast<HomeButtonAction>(SETTINGS.shortcutButtonTapAction),
                                   static_cast<HomeButtonAction>(SETTINGS.shortcutButtonDoubleTapAction),
                                   static_cast<HomeButtonAction>(SETTINGS.shortcutButtonLongPressAction));
    if (homeAction == HomeButtonAction::Ignore) homeAction = shortcutAction;
  }
#endif
  powerSleepFrame = false;
  powerSingleClickFrame = false;
  powerClickAction = CrossPointSettings::IGNORE;
  powerBackFrame = false;
  const bool classifyPower =
      CrossPointSettings::hasPowerDoubleClick() && SETTINGS.doublePwrBtn != CrossPointSettings::IGNORE;
  if (classifyPower && !gpio.isPressed(HalGPIO::BTN_DOWN) && !powerButtonInput.suppressesHold() &&
      !wasPowerReleaseConsumed()) {
    const auto click = powerButtonClickInput.update(millis(), gpio.isPressed(HalGPIO::BTN_POWER),
                                                    wasShortPowerReleased(), gpio.getPowerButtonHeldTime());
    powerSingleClickFrame = click == PowerButtonClickInput::Click::Single;
    if (click != PowerButtonClickInput::Click::None) {
      const auto action = click == PowerButtonClickInput::Click::Double ? SETTINGS.doublePwrBtn : SETTINGS.shortPwrBtn;
      powerClickAction = action;
      switch (action) {
        case CrossPointSettings::IGNORE:
          break;
        case CrossPointSettings::SLEEP:
          powerSleepFrame = true;
          break;
        case CrossPointSettings::PAGE_TURN:
          homeAction = HomeButtonAction::NextPage;
          break;
        case CrossPointSettings::FORCE_REFRESH:
          homeAction = HomeButtonAction::Refresh;
          break;
        case CrossPointSettings::FOOTNOTES:
          homeAction = HomeButtonAction::Footnotes;
          break;
        case CrossPointSettings::PWR_CONFIRM:
          homeAction = HomeButtonAction::Confirm;
          break;
        case CrossPointSettings::CREATE_CLIPPING:
          homeAction = HomeButtonAction::CreateClipping;
          break;
        case CrossPointSettings::PWR_BOOKMARK:
          homeAction = HomeButtonAction::Bookmark;
          break;
        case CrossPointSettings::PWR_SYNC:
          homeAction = HomeButtonAction::Sync;
          break;
        case CrossPointSettings::PWR_READER_MENU:
          homeAction = HomeButtonAction::ReaderMenu;
          break;
        case CrossPointSettings::PWR_FRONTLIGHT:
          homeAction = HomeButtonAction::ToggleFrontlight;
          break;
        case CrossPointSettings::PWR_SYNC_STATS_CLOCK:
          homeAction = HomeButtonAction::SyncStatsClock;
          break;
        case CrossPointSettings::PWR_SYNC_CLOCK:
          homeAction = HomeButtonAction::SyncClock;
          break;
        case CrossPointSettings::PWR_HOME:
          homeAction = HomeButtonAction::Home;
          break;
        case CrossPointSettings::PWR_BACK:
          powerBackFrame = true;
          break;
        default:
          break;  // Word Lookup and Previous Page are read through wasPowerAction().
      }
    }
  } else {
    powerButtonClickInput.reset();
  }
  // Without double-click classification, a short power click can carry Back or a home-button action
  // (see SHORT_PWRBTN): the reader shortcuts for touch boards without a Home key, and the syncs.
  if (!classifyPower && homeAction == HomeButtonAction::Ignore && wasShortPowerReleased()) {
    switch (SETTINGS.shortPwrBtn) {
      case CrossPointSettings::PWR_BOOKMARK:
        homeAction = HomeButtonAction::Bookmark;
        break;
      case CrossPointSettings::PWR_SYNC:
        homeAction = HomeButtonAction::Sync;
        break;
      case CrossPointSettings::PWR_READER_MENU:
        homeAction = HomeButtonAction::ReaderMenu;
        break;
      case CrossPointSettings::PWR_SYNC_STATS_CLOCK:
        homeAction = HomeButtonAction::SyncStatsClock;
        break;
      case CrossPointSettings::PWR_SYNC_CLOCK:
        homeAction = HomeButtonAction::SyncClock;
        break;
      case CrossPointSettings::PWR_HOME:
        homeAction = HomeButtonAction::Home;
        break;
      case CrossPointSettings::PWR_BACK:
        powerBackFrame = true;
        break;
      default:
        break;
    }
  }
  if (deferHomeButtonAction) {
    deferredPowerSleepFrame = deferredPowerSleepFrame || powerSleepFrame;
  } else {
    powerSleepFrame = powerSleepFrame || deferredPowerSleepFrame;
    deferredPowerSleepFrame = false;
  }
  if (deferHomeButtonAction) {
    // Keep the first action observed during a synchronous transfer. Home must
    // still be visible now so the transfer can cancel and unwind promptly.
    if (homeAction != HomeButtonAction::Ignore && deferredHomeAction == HomeButtonAction::Ignore) {
      deferredHomeAction = homeAction;
    }
  } else if (deferredHomeAction != HomeButtonAction::Ignore) {
    homeAction = deferredHomeAction;
    deferredHomeAction = HomeButtonAction::Ignore;
  }
  longPressFiredButtons &= pressedRawButtons();
}

// The physical buttons held right now. Long-press bookkeeping is keyed on these rather than on the
// logical Button the caller asked about, because the logical-to-physical mapping is not stable
// across a single hold: an action can rotate the screen (the ORIENTATION_CHANGE long press), and
// isNavDirectionSwapped() then hands the still-held button to a DIFFERENT logical name. Latching
// logically let that renamed button re-arm and fire again, rotating over and over for as long as it
// was held.
uint16_t MappedInputManager::pressedRawButtons() const {
  uint16_t mask = 0;
  for (uint8_t raw = 0; raw <= HalGPIO::BTN_POWER; ++raw) {
    if (gpio.isPressed(raw)) mask |= 1u << raw;
  }
  return mask;
}

bool MappedInputManager::isNavDirectionSwapped() const {
  // Touch boards always follow the rendered orientation; button-only boards keep the user toggle.
  // Home and settings render in portrait, so neither path swaps them.
  const auto orientation = renderer.getOrientation();
  return (gpio.hasTouch() || SETTINGS.frontButtonFollowOrientation) &&
         (orientation == GfxRenderer::PortraitInverted || orientation == GfxRenderer::LandscapeCounterClockwise);
}

MappedInputManager::Button MappedInputManager::mapScreenDirection(const Button button) const {
  return mapScreenDirectionFor(button, static_cast<uint8_t>(renderer.getOrientation()));
}

MappedInputManager::Button MappedInputManager::mapScreenDirectionFor(const Button button,
                                                                     const uint8_t orientation) const {
  // Rows follow GfxRenderer::Orientation's declared order.
  static constexpr uint8_t ORIENTATION_COUNT = 4;
  static constexpr Button directions[ORIENTATION_COUNT][4] = {
      {Button::Left, Button::Right, Button::Up, Button::Down},
      {Button::Down, Button::Up, Button::Left, Button::Right},
      {Button::Right, Button::Left, Button::Down, Button::Up},
      {Button::Up, Button::Down, Button::Right, Button::Left},
  };

  uint8_t direction = 0;
  switch (button) {
    case Button::ScreenLeft:
      direction = 0;
      break;
    case Button::ScreenRight:
      direction = 1;
      break;
    case Button::ScreenUp:
      direction = 2;
      break;
    case Button::ScreenDown:
      direction = 3;
      break;
    default:
      return button;
  }

  // Same policy as isNavDirectionSwapped(): touch boards always follow the rendered orientation,
  // button-only boards keep the user toggle. Page turning used to reach orientation handling
  // through that predicate, so gating this on the setting alone would silently drop the rotation
  // for touch users who leave the toggle off.
  const bool followOrientation = gpio.hasTouch() || SETTINGS.frontButtonFollowOrientation;
  // Clamped, not trusted: the orientation can arrive from a caller-supplied override (a persisted
  // setting), and an out-of-range value would index past the table.
  const uint8_t row = (followOrientation && orientation < ORIENTATION_COUNT) ? orientation : 0;
  return directions[row][direction];
}

// True when the screen's vertical axis currently resolves to the front buttons -- i.e. in either
// landscape, where the rotation hands the horizontal pair to the side buttons instead.
bool MappedInputManager::frontPairIsVerticalFor(const uint8_t orientation) const {
  const Button up = mapScreenDirectionFor(Button::ScreenUp, orientation);
  return up == Button::Left || up == Button::Right;
}

bool MappedInputManager::frontPairIsVertical() const {
  return frontPairIsVerticalFor(static_cast<uint8_t>(renderer.getOrientation()));
}

MappedInputManager::Button MappedInputManager::frontPairPrevious() const {
  return frontPairIsVertical() ? Button::ScreenUp : Button::ScreenLeft;
}

MappedInputManager::Button MappedInputManager::frontPairNext() const {
  return frontPairIsVertical() ? Button::ScreenDown : Button::ScreenRight;
}

// These return an ALREADY-RESOLVED logical button (Left/Right/Up/Down), unlike the live-orientation
// pair above which return a Screen* direction. That is the whole point: a Screen* button is resolved
// later by mapButton() -> mapScreenDirection(), which reads the LIVE orientation -- so handing one
// back here would let the content rotation the caller is trying to ignore creep in through the back
// door. Resolving now pins the answer to the orientation the caller actually asked for.
MappedInputManager::Button MappedInputManager::frontPairPrevious(const uint8_t orientation) const {
  const Button dir = frontPairIsVerticalFor(orientation) ? Button::ScreenUp : Button::ScreenLeft;
  return mapScreenDirectionFor(dir, orientation);
}

MappedInputManager::Button MappedInputManager::frontPairNext(const uint8_t orientation) const {
  const Button dir = frontPairIsVerticalFor(orientation) ? Button::ScreenDown : Button::ScreenRight;
  return mapScreenDirectionFor(dir, orientation);
}

namespace {
// The X3/X4 per-button action bound to a physical side button. Off-X3/X4 boards hide those rows,
// so both read Default there.
uint8_t sideActionOf(const uint8_t physical) {
  if (physical == HalGPIO::BTN_UP) return SETTINGS.sideButtonActionForUp();
  if (physical == HalGPIO::BTN_DOWN) return SETTINGS.sideButtonActionForDown();
  return CrossPointSettings::SIDE_BTN_DEFAULT;
}
}  // namespace

// A side button carrying a custom action answers to NO shared logical name while the reader is up:
// not Up/Down, and so not PageBack/PageForward, Screen*, or Nav* either, since all of those resolve
// through here. Suppressing it in one place is what keeps a remapped button from doing its own job
// AND the shared one in the same tick -- an Upper bound to "Next Page" used to also step the word
// cursor backwards through ScreenUp, and the two cancelled out. Outside the reader the flag is
// clear and the side buttons keep their ordinary list-navigation role.
bool MappedInputManager::sideRoleSuppressed(const uint8_t physical) const {
  return sideActionsActive && sideActionOf(physical) != CrossPointSettings::SIDE_BTN_DEFAULT;
}

// A side button's custom action fired this tick: the right button was released, no front-button
// ghost surrounds it, and the power button is idle so the Power+Down screenshot combo cannot also
// trip the Lower action. Deliberately reads raw GPIO -- the logical names are suppressed above.
bool MappedInputManager::sideActionFired(const uint8_t action) const {
  if (action == CrossPointSettings::SIDE_BTN_DEFAULT || action == CrossPointSettings::SIDE_BTN_NONE) return false;
  if (comboAction == action) return true;
  if (gpio.isPressed(HalGPIO::BTN_POWER) || gpio.wasReleased(HalGPIO::BTN_POWER)) return false;
  if (!sideReleaseAlone()) return false;
  return (SETTINGS.sideButtonActionForUp() == action && gpio.wasReleased(HalGPIO::BTN_UP)) ||
         (SETTINGS.sideButtonActionForDown() == action && gpio.wasReleased(HalGPIO::BTN_DOWN));
}

bool MappedInputManager::mapButton(const Button button, bool (HalGPIO::*fn)(uint8_t) const) const {
  switch (button) {
    case Button::Back:
      // Logical Back maps to user-configured front button.
      return (gpio.*fn)(SETTINGS.frontButtonBack);
    case Button::Confirm:
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
      // The Plus's shortcut key reaches Confirm only through its configured actions.
      if (BoardConfig::isMetalioEInk4Plus() && SETTINGS.frontButtonConfirm == HalGPIO::BTN_CONFIRM) return false;
#endif
      // Logical Confirm maps to user-configured front button.
      return (gpio.*fn)(SETTINGS.frontButtonConfirm);
    case Button::Left:
      // Logical Left maps to user-configured front button.
      return (gpio.*fn)(SETTINGS.frontButtonLeft);
    case Button::Right:
      // Logical Right maps to user-configured front button.
      return (gpio.*fn)(SETTINGS.frontButtonRight);
    case Button::Up:
      // Side buttons remain fixed for Up/Down.
      return !sideRoleSuppressed(HalGPIO::BTN_UP) && (gpio.*fn)(HalGPIO::BTN_UP);
    case Button::Down:
      // Side buttons remain fixed for Up/Down.
      return !sideRoleSuppressed(HalGPIO::BTN_DOWN) && (gpio.*fn)(HalGPIO::BTN_DOWN);
    case Button::Power:
      // Power button bypasses remapping.
      return (gpio.*fn)(HalGPIO::BTN_POWER);
    case Button::PageBack:
      // Reader page navigation uses the side buttons (Up = previous, Down = next, swapped when
      // the orientation flips them). Routed through Up/Down rather than raw GPIO so the custom
      // action suppression above applies here too, in one place.
      return mapButton(isNavDirectionSwapped() ? Button::Down : Button::Up, fn);
    case Button::PageForward:
      return mapButton(isNavDirectionSwapped() ? Button::Up : Button::Down, fn);
    case Button::NavNext:
      // Logical "next item": whichever buttons point down and right ON THE ROTATED SCREEN.
      // Deferring to the screen directions covers all four orientations; the isNavDirectionSwapped()
      // flip this replaces only handled the two 180 degree ones, leaving both landscapes unrotated.
      return mapButton(Button::ScreenDown, fn) || mapButton(Button::ScreenRight, fn);
    case Button::NavPrevious:
      // Logical "previous item": the up/left pair on the rotated screen, same reasoning.
      return mapButton(Button::ScreenUp, fn) || mapButton(Button::ScreenLeft, fn);
    case Button::ScreenLeft:
    case Button::ScreenRight:
    case Button::ScreenUp:
    case Button::ScreenDown:
      return mapButton(mapScreenDirection(button), fn);
  }

  return false;
}

namespace {
constexpr unsigned long TOUCH_HELD_OVERRIDE_WINDOW_MS = 250;
}  // namespace

void MappedInputManager::rememberTouchHeldTime() const {
  touchHeldOverrideValid = true;
  touchHeldOverrideMs = gpio.lastTouchHeldMs();
  touchHeldOverrideAt = millis();
}

bool MappedInputManager::wasScreenTapped(int& x, int& y) const {
  float nx = 0.0f;
  float ny = 0.0f;
  if (!gpio.wasTouchTap(nx, ny)) return false;
  int tapX = 0;
  int tapY = 0;
  renderer.tapToLogical(nx, ny, tapX, tapY);
  // A tap on the header back button is Button::Back (wasBackGesture), not a
  // screen tap: screens that route every tap (the keyboard's key router)
  // would otherwise swallow it before their Back check.
  if (HeaderBackTapTarget::contains(tapX, tapY)) return false;
  x = tapX;
  y = tapY;
  rememberTouchHeldTime();
  return true;
}

bool MappedInputManager::wasScreenTouchPressed(int& x, int& y) const {
  float nx = 0.0f;
  float ny = 0.0f;
  if (!gpio.wasTouchDown(nx, ny)) return false;
  renderer.tapToLogical(nx, ny, x, y);
  return true;
}

bool MappedInputManager::wasScreenTouchDown(int& x, int& y) const {
  float nx = 0.0f;
  float ny = 0.0f;
  unsigned long heldMs = 0;
  if (!gpio.isTouchTapCandidate(nx, ny, heldMs)) return false;
  if (heldMs < TOUCH_DOWN_SELECT_DELAY_MS) return false;
  renderer.tapToLogical(nx, ny, x, y);
  return true;
}

bool MappedInputManager::wasScreenLongPress(int& x, int& y) const {
  float nx = 0.0f;
  float ny = 0.0f;
  if (!gpio.wasTouchLongPress(nx, ny)) return false;
  // Consuming the long-press implies acting on it: suppress the rest of the
  // contact so the finger lift can't also tap whatever the action opened.
  gpio.suppressTouchContact();
  renderer.tapToLogical(nx, ny, x, y);
  return true;
}

bool MappedInputManager::isScreenTouchHeld(int& x, int& y) const {
  // Live contact position while the finger is down (no tap-slop gate) — drag tracking.
  float nx = 0.0f;
  float ny = 0.0f;
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  if (touchView != TouchView::Live) return false;
#endif
  if (!gpio.isTouchHeldAt(nx, ny)) return false;
  renderer.tapToLogical(nx, ny, x, y);
  return true;
}

bool MappedInputManager::wasScreenTouchReleased() const {
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  if (touchView != TouchView::Live) return touchView == TouchView::Released;
#endif
  return gpio.wasTouchReleased();
}

void MappedInputManager::suppressTouchContact() const { gpio.suppressTouchContact(); }

MappedInputManager::RowTouch MappedInputManager::rowTouch(int& row, const int top, const int rowStep,
                                                          const int rowCount, const int xStart, const int xEnd,
                                                          const int rowHeight) const {
  if (rowStep <= 0 || rowCount <= 0) return RowTouch::None;
  const auto hit = [&](const int x, const int y) {
    if (x < xStart || x >= xEnd || y < top) return false;
    const int r = (y - top) / rowStep;
    if (r >= rowCount) return false;
    if (rowHeight > 0 && (y - top) % rowStep >= rowHeight) return false;
    row = r;
    return true;
  };
  int x = 0;
  int y = 0;
  if (wasScreenTouchDown(x, y) && hit(x, y)) return RowTouch::Down;
  if (wasScreenTapped(x, y) && hit(x, y)) return RowTouch::Tap;
  return RowTouch::None;
}

MappedInputManager::RowTouch MappedInputManager::colTouch(int& col, const int left, const int colStep,
                                                          const int colCount, const int yStart, const int yEnd,
                                                          const int colWidth) const {
  if (colStep <= 0 || colCount <= 0) return RowTouch::None;
  const auto hit = [&](const int x, const int y) {
    if (y < yStart || y >= yEnd || x < left) return false;
    const int c = (x - left) / colStep;
    if (c >= colCount) return false;
    if (colWidth > 0 && (x - left) % colStep >= colWidth) return false;
    col = c;
    return true;
  };
  int x = 0;
  int y = 0;
  if (wasScreenTouchDown(x, y) && hit(x, y)) return RowTouch::Down;
  if (wasScreenTapped(x, y) && hit(x, y)) return RowTouch::Tap;
  return RowTouch::None;
}

bool MappedInputManager::decodeSwipe(int& sx, int& sy, int& ex, int& ey) const {
  float nxs = 0.0f;
  float nys = 0.0f;
  float nxe = 0.0f;
  float nye = 0.0f;
  if (!gpio.wasSwipe(nxs, nys, nxe, nye)) return false;
  renderer.tapToLogical(nxs, nys, sx, sy);
  renderer.tapToLogical(nxe, nye, ex, ey);
  return true;
}

MappedInputManager::SwipeDir MappedInputManager::wasSwipe(int* startX, int* startY) const {
  int sx = 0;
  int sy = 0;
  int ex = 0;
  int ey = 0;
  if (!decodeSwipe(sx, sy, ex, ey)) return SwipeDir::None;
  if (startX) *startX = sx;
  if (startY) *startY = sy;
  switch (fui::swipeDirection(sx, sy, ex, ey)) {
    case fui::SwipeDir::Left:
      return SwipeDir::Left;
    case fui::SwipeDir::Right:
      return SwipeDir::Right;
    case fui::SwipeDir::Up:
      return SwipeDir::Up;
    case fui::SwipeDir::Down:
      return SwipeDir::Down;
    default:
      return SwipeDir::None;
  }
}

// Edge classification (which swipe counts as an edge gesture) lives in the
// SDK; only the MEANING of each edge — back, menu, home, light panel, and the
// home-key remap — is decided here.
bool MappedInputManager::wasEdgeSwipe(const freeink::ui::ScreenEdge edge) const {
  int sx = 0;
  int sy = 0;
  int ex = 0;
  int ey = 0;
  if (!decodeSwipe(sx, sy, ex, ey)) return false;
  const bool hit = fui::edgeSwipe(edge, sx, sy, ex, ey, renderer.getScreenWidth(), renderer.getScreenHeight());
  if (hit) rememberTouchHeldTime();
  return hit;
}

bool MappedInputManager::wasBackGesture() const {
  // Tap on the header back button (rect recorded by BaseTheme::drawHeader;
  // empty on screens without one). Folded into Button::Back alongside the
  // swipe so every activity's existing Back handling picks it up.
  float nx = 0.0f;
  float ny = 0.0f;
  if (gpio.wasTouchTap(nx, ny)) {
    int tapX = 0;
    int tapY = 0;
    renderer.tapToLogical(nx, ny, tapX, tapY);
    if (HeaderBackTapTarget::contains(tapX, tapY)) {
      rememberTouchHeldTime();
      return true;
    }
  }
  // Back = left-to-right swipe starting near the left edge. Edge-anchored so that
  // mid-screen horizontal swipes stay available to activities that consume
  // SwipeDir::Left/Right (e.g. percent selection, image viewer).
  return wasEdgeSwipe(fui::ScreenEdge::Left);
}

bool MappedInputManager::wasTopEdgeDownSwipe() const { return wasEdgeSwipe(fui::ScreenEdge::Top); }

bool MappedInputManager::wasBottomEdgeUpSwipe() const { return wasEdgeSwipe(fui::ScreenEdge::Bottom); }

bool MappedInputManager::wasMenuGesture() const { return wasTopEdgeDownSwipe(); }

bool MappedInputManager::wasCoverPageKey(const bool prevPage, const bool onRelease) const {
  // Same Up/Down choice as Button::PageBack / PageForward.
  const bool up = prevPage != isNavDirectionSwapped();
  const uint8_t button = up ? HalGPIO::BTN_UP : HalGPIO::BTN_DOWN;
  return onRelease ? gpio.wasCapacitivePageKeyReleased(button) : gpio.wasCapacitivePageKeyPressed(button);
}

bool MappedInputManager::wasReaderMenuSwipeUp() const { return gpio.hasHomeKey() && wasBottomEdgeUpSwipe(); }

bool MappedInputManager::wasHomeGesture() const {
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  if (remoteInput.button == RemoteButton::Home) return true;
#endif
  // With a Home key the bottom edge is free for the reader menu.
  return homeAction == HomeButtonAction::Home || (!gpio.hasHomeKey() && wasBottomEdgeUpSwipe());
}

bool MappedInputManager::wasLightPanelGesture() const { return wasTopEdgeDownSwipe(); }

bool MappedInputManager::wasPowerConfirmClick() const {
  if (SETTINGS.shortPwrBtn != CrossPointSettings::SHORT_PWRBTN::PWR_CONFIRM) return false;
  if (CrossPointSettings::hasPowerDoubleClick() && SETTINGS.doublePwrBtn != CrossPointSettings::IGNORE) return false;
  return wasShortPowerReleased();
}

bool MappedInputManager::injectRemoteClick(const RemoteButton button) {
  if (gpio.wasAnyPressed() || gpio.wasAnyReleased() || isPressed(Button::Confirm) || isPressed(Button::Back))
    return false;
  return remoteInput.click(button);
}

bool MappedInputManager::wasConfirmAction() const {
  return homeAction == HomeButtonAction::Confirm || comboAction == static_cast<uint8_t>(SideButtonAction::Confirm);
}

bool MappedInputManager::wasPressed(const Button button) const {
  if (button == Button::Confirm && remoteInput.button == RemoteButton::Confirm) return true;
  if (button == Button::Back && remoteInput.button == RemoteButton::Back) return true;
  if ((button == Button::NavNext || button == Button::Right) && remoteInput.button == RemoteButton::Next) return true;
  if ((button == Button::NavPrevious || button == Button::Left) && remoteInput.button == RemoteButton::Previous)
    return true;
  if (button == Button::Confirm && wasConfirmAction()) return true;
  if (button == Button::Back && (powerBackFrame || wasBackGesture())) return true;
  if (button == Button::Confirm && wasPowerConfirmClick()) return true;
  return mapButton(button, &HalGPIO::wasPressed);
}

bool MappedInputManager::wasPowerAction(const uint8_t action) const {
  if (CrossPointSettings::hasPowerDoubleClick() && SETTINGS.doublePwrBtn != CrossPointSettings::IGNORE) {
    return powerClickAction == action;
  }
  return SETTINGS.shortPwrBtn == action && wasPowerSingleClick() && !gpio.wasReleased(HalGPIO::BTN_DOWN);
}

bool MappedInputManager::wasReleased(const Button button) const {
  if (button == Button::Power && CrossPointSettings::hasPowerDoubleClick() &&
      SETTINGS.doublePwrBtn != CrossPointSettings::IGNORE) {
    return false;  // Classified clicks are dispatched once through homeAction.
  }
  if (button == Button::Confirm && remoteInput.button == RemoteButton::Confirm) return true;
  if (button == Button::Back && remoteInput.button == RemoteButton::Back) return true;
  if ((button == Button::NavNext || button == Button::Right) && remoteInput.button == RemoteButton::Next) return true;
  if ((button == Button::NavPrevious || button == Button::Left) && remoteInput.button == RemoteButton::Previous)
    return true;
  if (button == Button::Confirm && wasConfirmAction()) return true;
  if (button == Button::Back && (powerBackFrame || wasBackGesture())) return true;
  if (button == Button::Confirm && wasPowerConfirmClick()) return true;
  return mapButton(button, &HalGPIO::wasReleased);
}

bool MappedInputManager::wasLongPressed(const Button button, const unsigned long thresholdMs) const {
  if (!isPressed(button)) return false;
  const uint16_t held = pressedRawButtons();
  if ((longPressFiredButtons & held) != 0 || getHeldTime() < thresholdMs) return false;
  longPressFiredButtons |= held;
  suppressNextRelease(held);
  if (mapButton(button, &HalGPIO::isCapacitivePagePressed)) {
    HalHaptics::longPress(SETTINGS.vibration == CrossPointSettings::VIBRATION_TOUCH_PAGE, SETTINGS.hapticIntensity);
  }
  return true;
}

bool MappedInputManager::wasClickedAtOnce(const Button button) const {
  if (wasLongPressed(button, 0)) return true;
  // A key shared by Confirm and Power reports its press and release in one frame.
  return wasReleased(button) && (!mapButton(button, &HalGPIO::wasReleased) || mapButton(button, &HalGPIO::wasPressed));
}

void MappedInputManager::suppressNextRelease(const uint16_t rawButtons) const {
  suppressedReleaseButtons |= rawButtons;
}

bool MappedInputManager::consumeSuppressedRelease() const {
  uint16_t released = 0;
  for (uint8_t raw = 0; raw <= HalGPIO::BTN_POWER; ++raw) {
    const uint16_t bit = 1u << raw;
    if ((suppressedReleaseButtons & bit) != 0 && gpio.wasReleased(raw)) released |= bit;
  }
  suppressedReleaseButtons &= ~released;
  return released != 0;
}

bool MappedInputManager::isPressed(const Button button) const { return mapButton(button, &HalGPIO::isPressed); }

bool MappedInputManager::wasAnyPressed() const { return gpio.wasAnyPressed(); }

bool MappedInputManager::buttonCursorShown() { return !BoardConfig::hasTouch() || buttonsInUse; }

bool MappedInputManager::sideReleaseAlone() const {
  return side_button::loneRelease(millis(), lastFrontActivityMs, SIDE_GHOST_WINDOW_MS);
}

bool MappedInputManager::wasAnyReleased() const { return gpio.wasAnyReleased(); }

unsigned long MappedInputManager::getHeldTime() const {
  // A mapped action has its own meaning, independent of the contact duration.
  if (hasRemoteClick() || homeAction != HomeButtonAction::Ignore || powerBackFrame ||
      comboAction != static_cast<uint8_t>(SideButtonAction::None)) {
    return 0;
  }
  if (!gpio.wasAnyPressed() && !gpio.wasAnyReleased() && touchHeldOverrideValid &&
      millis() - touchHeldOverrideAt <= TOUCH_HELD_OVERRIDE_WINDOW_MS) {
    return touchHeldOverrideMs;
  }
  touchHeldOverrideValid = false;
  return gpio.getHeldTime();
}

MappedInputManager::Labels MappedInputManager::mapLabels(const char* back, const char* confirm, const char* previous,
                                                         const char* next) const {
  // Swap previous/next labels to match the page turn direction swap in INVERTED and LANDSCAPE_CCW.
  const bool swapLabels = isNavDirectionSwapped();
  const char* leftLabel = swapLabels ? next : previous;
  const char* rightLabel = swapLabels ? previous : next;

  return mapFrontLabels(back, confirm, leftLabel, rightLabel);
}

MappedInputManager::Labels MappedInputManager::mapDirectionalLabels(const char* back, const char* confirm,
                                                                    const char* left, const char* right, const char* up,
                                                                    const char* down) const {
  const auto labelForButton = [&](const Button rawButton) {
    if (mapScreenDirection(Button::ScreenLeft) == rawButton) return left;
    if (mapScreenDirection(Button::ScreenRight) == rawButton) return right;
    if (mapScreenDirection(Button::ScreenUp) == rawButton) return up;
    if (mapScreenDirection(Button::ScreenDown) == rawButton) return down;
    return "";
  };
  return mapFrontLabels(back, confirm, labelForButton(Button::Left), labelForButton(Button::Right));
}

MappedInputManager::Labels MappedInputManager::mapFrontLabels(const char* back, const char* confirm, const char* left,
                                                              const char* right) const {
  // Build the label order based on the configured hardware mapping.
  auto labelForHardware = [&](uint8_t hw) -> const char* {
    // Compare against configured logical roles and return the matching label.
    if (hw == SETTINGS.frontButtonBack) {
      return back;
    }
    if (hw == SETTINGS.frontButtonConfirm) {
      return confirm;
    }
    if (hw == SETTINGS.frontButtonLeft) {
      return left;
    }
    if (hw == SETTINGS.frontButtonRight) {
      return right;
    }
    return "";
  };

  const auto buttons = frontButtonsInPhysicalOrder();
  return {labelForHardware(buttons[0]), labelForHardware(buttons[1]), labelForHardware(buttons[2]),
          labelForHardware(buttons[3])};
}

std::array<uint8_t, 4> MappedInputManager::frontButtonsInPhysicalOrder() {
  if (BoardConfig::isOnePage()) {
    return {HalGPIO::BTN_BACK, HalGPIO::BTN_LEFT, HalGPIO::BTN_RIGHT, HalGPIO::BTN_CONFIRM};
  }
  return {HalGPIO::BTN_BACK, HalGPIO::BTN_CONFIRM, HalGPIO::BTN_LEFT, HalGPIO::BTN_RIGHT};
}

int MappedInputManager::getPressedFrontButton() const {
  // Scan the raw front buttons in hardware order.
  // This bypasses remapping so the remap activity can capture physical presses.
  if (gpio.wasPressed(HalGPIO::BTN_BACK)) {
    return HalGPIO::BTN_BACK;
  }
  if (gpio.wasPressed(HalGPIO::BTN_CONFIRM)) {
    return HalGPIO::BTN_CONFIRM;
  }
  if (gpio.wasPressed(HalGPIO::BTN_LEFT)) {
    return HalGPIO::BTN_LEFT;
  }
  if (gpio.wasPressed(HalGPIO::BTN_RIGHT)) {
    return HalGPIO::BTN_RIGHT;
  }
  return -1;
}
