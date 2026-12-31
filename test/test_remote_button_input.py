"""Run with python3 test/test_remote_button_input.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/MappedInputManager.cpp").read_text()
settings_header = (ROOT / "src/CrossPointSettings.h").read_text()
power_actions = "enum SHORT_PWRBTN {" + settings_header.split(
    "enum SHORT_PWRBTN {", 1
)[1].split("};", 1)[0] + "};"
# Exercise production frame/dispatch methods with physical input under test control.
methods = []
for signature, following in (
    ("void MappedInputManager::update(", "bool MappedInputManager::isNavDirectionSwapped("),
    ("bool MappedInputManager::wasHomeGesture(", "bool MappedInputManager::wasLightPanelGesture("),
    ("bool MappedInputManager::injectRemoteClick(", "bool MappedInputManager::wasLongPressed("),
    ("bool MappedInputManager::isPressed(", "MappedInputManager::Labels MappedInputManager::mapLabels("),
):
    methods.append(signature + source.split(signature, 1)[1].split(following, 1)[0])
methods.append("bool MappedInputManager::wasPowerConfirmClick() const" + source.split(
    "bool MappedInputManager::wasPowerConfirmClick() const", 1
)[1].split("bool MappedInputManager::injectRemoteClick(", 1)[0])

stub = r"""
#pragma once
#include <cstdint>
struct HalGPIO {
  enum { BTN_BACK, BTN_CONFIRM, BTN_LEFT, BTN_RIGHT, BTN_UP, BTN_DOWN, BTN_POWER };
  bool pressed = false, released = false, held = false;
  bool anyButtonDownRaw() const { return held; }
  bool physicalPowerHeld = false;
  uint8_t button = 0;
  unsigned long powerHeldMs = 20;
  void update() {}
  uint32_t captureAt = 1000;
  bool homePress = false;
  uint32_t touchFrameTime() const { return captureAt; }
  bool wasAnyPressed() const { return pressed; }
  bool wasAnyReleased() const { return released; }
  bool wasPressed(uint8_t b) const { return b == button && pressed; }
  bool wasReleased(uint8_t b) const { return b == button && released; }
  bool isPressed(uint8_t b) const { return b == button && held; }
  bool isPowerButtonPhysicallyPressed() const { return physicalPowerHeld; }
  bool hasTouch() const { return true; }
  unsigned long getHeldTime() const { return 900; }
  unsigned long getPowerButtonHeldTime() const { return powerHeldMs; }
  bool wasCapacitivePagePressed() const { return false; }
  bool homeKey = false;
  bool hasHomeKey() const { return homeKey; }
  bool homeKeyTapped = false;
  bool wasHomeKeyTapped() const { return homeKeyTapped; }
  bool wasHomeKeyLongPressed() const { return false; }
  bool wasHomeKeyPressed() const { return homePress; }
  bool wasPinch(float&) const { return false; }
  bool wasTouchActivity() const { return false; }
};
"""
harness = r"""
#include <cassert>
#include "MappedInputManager.h"
#include "util/SideButtonActions.h"
class GfxRenderer {};
namespace BoardConfig {
  enum class InputStyle { DigitalButtons, DigitalConfirmPowerHold };
  struct {
    InputStyle inputStyle = InputStyle::DigitalButtons;
  } ACTIVE;
  bool x4Pro = false;
  bool isX4Pro() { return x4Pro; }
  bool paperMono = false;
  bool isPaperMono() { return paperMono; }
  bool isMetalioEInk4Plus() { return false; }
}
unsigned long clockMs = 1000;
unsigned long millis() { return clockMs; }
constexpr unsigned long TOUCH_HELD_OVERRIDE_WINDOW_MS = 250;
constexpr unsigned long SHORTCUT_BUTTON_LONG_PRESS_MS = 500;
struct CrossPointSettings {
  enum { VIBRATION_OFF, VIBRATION_TOUCH_PAGE };
  POWER_ACTIONS
  int shortPwrBtn = IGNORE, doublePwrBtn = PWR_FRONTLIGHT;
  static bool hasPowerDoubleClick() {
    return BoardConfig::ACTIVE.inputStyle != BoardConfig::InputStyle::DigitalConfirmPowerHold;
  }
  uint16_t getPowerButtonDuration() const { return shortPwrBtn == SLEEP ? 10 : 400; }
  int vibration = VIBRATION_OFF, hapticIntensity = 0;
  int homeButtonTapAction = 0, homeButtonDoubleTapAction = 0, homeButtonLongPressAction = 0;
  int shortcutButtonTapAction = 0, shortcutButtonDoubleTapAction = 0, shortcutButtonLongPressAction = 0;
} SETTINGS;
struct HalHaptics {
  static void feedback(bool, bool, int) {}
  static void longPress(bool, int) {}
};
namespace BoardConfig {
inline bool hasTouch() { return false; }
}
bool MappedInputManager::mapButton(Button b, bool (HalGPIO::*fn)(uint8_t) const) const {
  return (gpio.*fn)(static_cast<uint8_t>(b));
}
bool bottomSwipe = false;
bool MappedInputManager::wasBottomEdgeUpSwipe() const { return bottomSwipe; }
bool MappedInputManager::wasBackGesture() const { return false; }
MappedInputManager::SwipeDir MappedInputManager::wasSwipe(int*, int*) const { return SwipeDir::None; }
""" + "\n".join(methods) + r"""
int main() {
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  using Button = MappedInputManager::Button;
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  input.update();
  assert(input.injectRemoteClick(RemoteButton::Home));
  assert(input.wasHomeGesture() && !input.wasReleased(Button::Back));
  input.update();
  assert(!input.wasHomeGesture());
#endif
  // With a Home key the bottom edge belongs to Swipe Up for Reader Menu. The Home action works either way.
  for (bool homeKey : {false, true}) {
    gpio.homeKey = homeKey;
    input.update();
    bottomSwipe = true;
    assert(input.wasHomeGesture() == !homeKey);
    bottomSwipe = false;
    assert(!input.wasHomeGesture());
  }
  SETTINGS.homeButtonDoubleTapAction = static_cast<int>(HomeButtonAction::Ignore);
  gpio.homeKeyTapped = true;
  input.update();
  assert(input.wasHomeGesture());
  gpio.homeKeyTapped = false;
  gpio.homeKey = false;
  input.update();
  assert(!input.wasHomeGesture());

  // Power + Up or Down set to Confirm outlives the passes the combination takes, until it is cleared.
  input.setComboAction(static_cast<uint8_t>(SideButtonAction::Confirm));
  input.update();
  input.update();
  assert(input.wasReleased(Button::Confirm) && input.wasPressed(Button::Confirm));
  assert(!input.wasReleased(Button::Back));
  assert(input.getHeldTime() == 0);  // a long combination is still a plain Confirm
  input.clearComboAction();
  assert(input.getHeldTime() == 900);
  assert(!input.wasReleased(Button::Confirm) && !input.wasPressed(Button::Confirm));
  struct Mapping { RemoteButton remote; Button button; Button other; };
  for (const auto mapping : {
      Mapping{RemoteButton::Confirm, Button::Confirm, Button::Back},
      Mapping{RemoteButton::Back, Button::Back, Button::Confirm},
      Mapping{RemoteButton::Next, Button::NavNext, Button::NavPrevious},
      Mapping{RemoteButton::Next, Button::Right, Button::Left},
      Mapping{RemoteButton::Previous, Button::NavPrevious, Button::NavNext},
      Mapping{RemoteButton::Previous, Button::Left, Button::Right}}) {
    const auto remote = mapping.remote;
    const auto button = mapping.button;
    const auto other = mapping.other;
    input.update();
    assert(input.injectRemoteClick(remote));
    assert(input.hasRemoteClick());
    assert(input.wasPressed(button) && input.wasReleased(button));
    assert(!input.wasPressed(other) && !input.wasReleased(other));
    assert(!input.isPressed(button) && input.getHeldTime() == 0);
    assert(!input.injectRemoteClick(remote));
    input.update();
    assert(!input.hasRemoteClick());
    assert(!input.wasPressed(button) && !input.wasReleased(button));
    assert(input.getHeldTime() == 900);
  }
  // Physical edges and held Confirm/Back must win over a simultaneous remote click.
  gpio.pressed = true;
  assert(!input.injectRemoteClick(RemoteButton::Confirm));
  gpio.pressed = false;
  gpio.released = true;
  assert(!input.injectRemoteClick(RemoteButton::Back));
  gpio.released = false;
  gpio.held = true;
  for (Button button : {Button::Confirm, Button::Back}) {
    gpio.button = static_cast<uint8_t>(button);
    assert(!input.injectRemoteClick(RemoteButton::Confirm));
    assert(!input.injectRemoteClick(RemoteButton::Back));
  }
  gpio.held = false;
  assert(input.injectRemoteClick(RemoteButton::Back));

  // All power-bound reader shortcuts share duration and startup qualification.
  const auto doubleAction = SETTINGS.doublePwrBtn;
  SETTINGS.doublePwrBtn = SETTINGS.IGNORE;
  gpio.button = HalGPIO::BTN_POWER;
  for (int action : {SETTINGS.PWR_BOOKMARK, SETTINGS.PWR_SYNC, SETTINGS.PWR_READER_MENU}) {
    SETTINGS.shortPwrBtn = action;
    for (bool restartHold : {false, true}) {
      input.beginPowerInput(false, restartHold);
      gpio.held = true; gpio.released = false; gpio.powerHeldMs = 100;
      input.update();
      gpio.held = false; gpio.released = true; gpio.physicalPowerHeld = true;
      input.update(true);
      assert((input.homeButtonAction() != HomeButtonAction::Ignore) == !restartHold);
      gpio.released = false; gpio.physicalPowerHeld = false;
      input.update();
      assert((input.homeButtonAction() != HomeButtonAction::Ignore) == !restartHold);
      input.update();
      assert(input.homeButtonAction() == HomeButtonAction::Ignore);
    }
    input.beginPowerInput(false, false);
    gpio.held = true; gpio.powerHeldMs = 0;
    input.update();
    gpio.held = false; gpio.released = true; gpio.powerHeldMs = 1000;
    input.update(true);
    assert(input.homeButtonAction() == HomeButtonAction::Ignore);
    gpio.released = false;
    input.update();
    assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  }

  // Sticky's consumed key remains physically held before logical Power appears.
  SETTINGS.shortPwrBtn = SETTINGS.IGNORE;
  BoardConfig::ACTIVE.inputStyle = BoardConfig::InputStyle::DigitalConfirmPowerHold;
  gpio.released = false; gpio.held = false; gpio.physicalPowerHeld = true;
  input.beginPowerInput(true, true);
  input.update();
  assert(!input.powerSleepRequested() && input.suppressPowerAfterRestart());
  input.beginPowerInput(input.suppressPowerAfterRestart(), true);
  gpio.held = true; gpio.powerHeldMs = 1000;
  input.update();
  assert(!input.powerSleepRequested());
  gpio.held = false; gpio.physicalPowerHeld = false; gpio.released = true;
  input.update();
  assert(input.wasPowerReleaseConsumed() && !input.wasShortPowerReleased());
  assert(!input.powerSleepRequested());

  // Sticky Sleep emits logical Power immediately; work can delay polling until release.
  SETTINGS.shortPwrBtn = SETTINGS.SLEEP;
  input.beginPowerInput(false, false);
  gpio.released = false; gpio.held = true; gpio.powerHeldMs = 0;
  input.update();
  assert(!input.powerSleepRequested());
  gpio.held = false; gpio.released = true; gpio.powerHeldMs = 600;
  input.update();
  assert(input.powerSleepRequested());
  assert(input.wasPowerReleaseConsumed() && !input.wasShortPowerReleased());
  checkSleepDispatch(input, gpio);
  gpio.released = false;
  input.update();
  assert(!input.powerSleepRequested());

  // A shared key released before its logical Power threshold emits Confirm instead.
  SETTINGS.shortPwrBtn = SETTINGS.IGNORE;
  gpio.button = HalGPIO::BTN_CONFIRM;
  gpio.released = true;
  input.beginPowerInput(true, true);
  input.update();
  assert(input.wasPowerReleaseConsumed());
  assert(!input.wasShortPowerReleased());
  input.beginPowerInput(false, false);
  input.update();
  assert(!input.wasPowerReleaseConsumed());
  assert(input.wasReleased(Button::Confirm) && !input.wasShortPowerReleased());
  BoardConfig::ACTIVE.inputStyle = BoardConfig::InputStyle::DigitalButtons;

  SETTINGS.shortPwrBtn = SETTINGS.PWR_CONFIRM;
  gpio.button = HalGPIO::BTN_POWER;
  for (bool suppress : {false, true}) {
    input.beginPowerInput(suppress, suppress);
    gpio.held = true; gpio.released = false; gpio.powerHeldMs = 0;
    input.update();
    gpio.held = false; gpio.released = true; gpio.powerHeldMs = 100;
    input.update();
    assert(input.wasPressed(Button::Confirm) == !suppress);
    assert(input.wasReleased(Button::Confirm) == !suppress);
  }
  // Without a double-click action, a short click is Back on its own frame.
  SETTINGS.shortPwrBtn = SETTINGS.PWR_BACK;
  input.beginPowerInput(false, false);
  gpio.held = true; gpio.released = false; gpio.powerHeldMs = 0;
  input.update();
  assert(!input.wasPressed(Button::Back));
  gpio.held = false; gpio.released = true; gpio.powerHeldMs = 100;
  input.update();
  assert(input.wasPressed(Button::Back) && input.wasReleased(Button::Back));
  assert(!input.wasReleased(Button::Confirm) && input.getHeldTime() == 0);
  gpio.released = false;
  input.update();
  assert(!input.wasPressed(Button::Back) && !input.wasReleased(Button::Back));
  SETTINGS.doublePwrBtn = doubleAction;
}
"""
harness = harness.replace("POWER_ACTIONS", power_actions)
manager_source = (ROOT / "src/activities/ActivityManager.cpp").read_text()
remote_shortcut = "bool ActivityManager::remoteShortcut(" + manager_source.split(
    "bool ActivityManager::remoteShortcut(", 1
)[1].split("bool ActivityManager::remoteTurn(", 1)[0]
remote_turn = remote_shortcut + "bool ActivityManager::remoteTurn(" + manager_source.split(
    "bool ActivityManager::remoteTurn(", 1
)[1].split("bool ActivityManager::handleForcedRefresh()", 1)[0]
harness = harness.replace("int main() {", r"""
#include <algorithm>
#include <atomic>
#include <memory>
#include "activities/reader/RemoteTurnGate.h"
struct RenderLock {
  static inline bool busy = false;
  static bool peek() { return busy; }
};
constexpr int MAX_QUEUED_REMOTE_TURNS = 3;
constexpr unsigned long QUEUED_REMOTE_TURN_MAX_AGE_MS = 4000;
namespace bleturner {
bool radioStopped = true;
bool beforeScreenChange(uint32_t, bool) { return radioStopped; }
int connects = 0;
void requestConnect() { connects++; }
}
struct ReaderActivity {
  std::atomic<bool> pageRendered{true};
  std::atomic<bool> chapterChanging{false};
  bool menu = false;
  int pages = 0, chapters = 0, interrupts = 0, remoteTurns = 0, forwardPages = 0;
  void noteRemoteTurn(bool forward, bool skip) {
    remoteTurns++;
    forwardPages += forward && !skip;
  }
  bool inputOverPage() const { return menu; }
  void interruptBackgroundWork() { interrupts++; }
  int menus = 0;
  int bookmarkedPage = -1, syncedPage = -1;
  bool autoTurn = true;
  void stopAutoPageTurn() { autoTurn = false; }
  bool startProgressSync() { syncedPage = pages; return true; }
  bool loading = false, shortcuts = true;
  bool supportsRemoteShortcuts() const { return shortcuts; }
  bool remoteShortcut(RemoteShortcut shortcut) {
    if (loading) return false;
    if (shortcut == RemoteShortcut::Bookmark) bookmarkedPage = pages;
    menus += shortcut == RemoteShortcut::ReaderMenu ? 1 : 0;
    return true;
  }
  bool pageTurn(bool forward) { pages += forward ? 1 : -1; return true; }
  bool skipPages(int step) { chapters += step; chapterChanging = true; return true; }
};
struct ActivityManager {
  MappedInputManager& mappedInput;
  std::unique_ptr<ReaderActivity> currentActivity = std::make_unique<ReaderActivity>();
  bool context = true, foregroundReaderShown = true;
  std::atomic<bool> requestedUpdate{false};
  uint32_t screenVisit = 1;
  int8_t queuedRemoteTurns = 0;
  RemoteButton queuedRemoteClick = RemoteButton::None;
  RemoteShortcut queuedRemoteShortcut = RemoteShortcut::None;
  int8_t queuedTurnsBeforeBookmark = 0;
  bool queuedRemoteSync = false, radioStoppedForSync = false;
  enum class PendingAction { None, Replace };
  PendingAction pendingAction = PendingAction::None;
  uint32_t queuedRemoteTurnVisit = 0;
  unsigned long queuedRemoteTurnAtMs = 0;
  void noteQueuedRemoteInput();
  bool remoteBookmarkWaiting() const {
    return queuedRemoteTurnVisit == screenVisit && queuedRemoteShortcut == RemoteShortcut::Bookmark;
  }
  bool isRemoteReaderContext() const { return context; }
  ReaderActivity* foregroundReader() const { return foregroundReaderShown ? currentActivity.get() : nullptr; }
  bool remoteClick(RemoteButton button) { return mappedInput.injectRemoteClick(button); }
  void requestUpdate() {}
  bool remoteTurn(bool forward, bool chapter);
  bool remoteShortcut(RemoteShortcut shortcut);
  bool remoteSync();
  bool applyQueuedRemoteInput();
};
""" + remote_turn + r"""
void checkRouting(MappedInputManager& input) {
  ActivityManager manager{input};
  input.update();
  assert(manager.remoteTurn(true, false));
  assert(manager.currentActivity->pages == 1 && !input.hasRemoteClick());
  assert(manager.currentActivity->remoteTurns == 1);  // the turn earns the book's session
  for (bool reader : {true, false}) {
    manager.foregroundReaderShown = reader;
    manager.currentActivity->menu = true;
    for (bool forward : {true, false}) {
      input.update();
      assert(manager.remoteTurn(forward, false));
      assert(input.wasPressed(forward ? MappedInputManager::Button::NavNext
                                     : MappedInputManager::Button::NavPrevious));
      assert(manager.currentActivity->pages == 1);
      assert(!manager.remoteTurn(forward, false));
    }
    input.update();
    assert(!manager.remoteTurn(true, true));
    assert(manager.currentActivity->chapters == 0 && !input.hasRemoteClick());
  }
  manager.context = false;
  assert(!manager.remoteTurn(true, false));
}
void checkQueue(MappedInputManager& input) {
  bleturner::connects = 0;
  ActivityManager manager{input};
  input.update();
  // Presses during a draw are kept, capped at three, and interrupt the render task's background work.
  RenderLock::busy = true;
  for (int i = 0; i < 5; i++) assert(manager.remoteTurn(true, false));
  assert(manager.currentActivity->pages == 0 && manager.currentActivity->interrupts == 5);
  assert(!manager.applyQueuedRemoteInput());
  assert(!manager.remoteTurn(true, true));  // chapter skips are not queued
  RenderLock::busy = false;
  for (int i = 0; i < 3; i++) assert(manager.applyQueuedRemoteInput());
  assert(!manager.applyQueuedRemoteInput());
  assert(manager.currentActivity->pages == 3);
  assert(manager.currentActivity->remoteTurns == 3);  // replayed turns earn the session too
  assert(manager.currentActivity->forwardPages == 3);
  // Next chapter, then next page before the chapter is drawn: the turn waits for the new chapter.
  assert(manager.remoteTurn(true, true) && manager.remoteTurn(true, false));
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 3);
  manager.currentActivity->chapterChanging = false;
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 4);
  // A second skip needs no page, and drops the turn meant for the chapter it leaves.
  assert(manager.remoteTurn(true, true) && manager.remoteTurn(true, false) && manager.remoteTurn(true, true));
  manager.currentActivity->chapterChanging = false;
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->chapters == 3);
  assert(manager.remoteTurn(false, false) && manager.currentActivity->pages == 3);
  assert(manager.currentActivity->forwardPages == 4);  // neither the chapter skips nor the turn back
  // Opposite turns cancel; a changed screen drops what is left.
  RenderLock::busy = true;
  assert(manager.remoteTurn(true, false) && manager.remoteTurn(false, false) && manager.remoteTurn(false, false));
  RenderLock::busy = false;
  manager.screenVisit++;
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 3);
  // A held shortcut replaces the held turns: it opens something over the page.
  manager.queuedRemoteTurnVisit = manager.screenVisit;
  manager.queuedRemoteTurnAtMs = millis();
  manager.queuedRemoteTurns = 2;
  manager.queuedRemoteShortcut = RemoteShortcut::ReaderMenu;
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->menus == 1);
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 3);
  // A held bookmark stays on the page: next, next, bookmark, next marks page 5 and ends on page 6.
  RenderLock::busy = true;
  assert(manager.remoteTurn(true, false) && manager.remoteTurn(true, false));
  assert(manager.remoteShortcut(RemoteShortcut::Bookmark) && manager.remoteTurn(true, false));
  RenderLock::busy = false;
  assert(manager.applyQueuedRemoteInput() && manager.applyQueuedRemoteInput());
  manager.currentActivity->loading = true;  // the turn crossed into a chapter that is not loaded yet
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->bookmarkedPage == -1);
  manager.currentActivity->loading = false;
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->bookmarkedPage == 5);
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 6);
  assert(!manager.applyQueuedRemoteInput());
  // Presses that arrive after the drawing ended do not overtake the ones still waiting.
  RenderLock::busy = true;
  assert(manager.remoteTurn(true, false));
  RenderLock::busy = false;
  assert(manager.remoteShortcut(RemoteShortcut::Bookmark) && manager.remoteTurn(true, false));
  assert(manager.currentActivity->pages == 6 && manager.currentActivity->bookmarkedPage == 5);
  while (manager.applyQueuedRemoteInput()) {
  }
  assert(manager.currentActivity->bookmarkedPage == 7 && manager.currentActivity->pages == 8);
  // A book without shortcuts refuses the bookmark at once, so it cannot hold back the turns.
  manager.currentActivity->shortcuts = false;
  RenderLock::busy = true;
  assert(!manager.remoteShortcut(RemoteShortcut::Bookmark) && manager.remoteTurn(true, false));
  RenderLock::busy = false;
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 9);
  // A sync runs after the turns before it, and only once the radio has stopped.
  RenderLock::busy = true;
  assert(manager.remoteTurn(true, false) && manager.remoteSync() && !manager.currentActivity->autoTurn);
  assert(!manager.applyQueuedRemoteInput());
  RenderLock::busy = false;
  bleturner::radioStopped = false;
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->pages == 10);
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->syncedPage == -1);
  clockMs += 8000;  // a silent remote holds its link longer than queued presses are kept
  assert(!manager.applyQueuedRemoteInput() && manager.queuedRemoteSync);
  bleturner::radioStopped = true;
  assert(manager.applyQueuedRemoteInput() && manager.currentActivity->syncedPage == 10);
  // The sync screen is on its way: the radio stays off. Once it is in front, nothing is left to do.
  manager.pendingAction = ActivityManager::PendingAction::Replace;
  assert(!manager.applyQueuedRemoteInput() && bleturner::connects == 0);
  manager.pendingAction = ActivityManager::PendingAction::None;
  manager.screenVisit++;
  assert(!manager.applyQueuedRemoteInput() && bleturner::connects == 0 && !manager.radioStoppedForSync);
  // A sync that could not start leaves the book in front: the radio comes back, once.
  assert(manager.remoteSync() && manager.applyQueuedRemoteInput());
  assert(!manager.applyQueuedRemoteInput() && !manager.applyQueuedRemoteInput() && bleturner::connects == 1);
  // The same when a menu opens while the radio is still stopping: first the stop ends, then it reconnects.
  bleturner::radioStopped = false;
  assert(manager.remoteSync() && !manager.applyQueuedRemoteInput());
  manager.currentActivity->menu = true;
  assert(!manager.applyQueuedRemoteInput() && !manager.applyQueuedRemoteInput() && bleturner::connects == 1);
  bleturner::radioStopped = true;
  assert(!manager.applyQueuedRemoteInput() && bleturner::connects == 2);
  manager.currentActivity->menu = false;
  // Not over a menu, and not on another screen than the one it was pressed on.
  manager.currentActivity->syncedPage = -1;
  manager.currentActivity->menu = true;
  assert(!manager.remoteSync());
  manager.currentActivity->menu = false;
  assert(manager.remoteSync());
  manager.screenVisit++;
  assert(!manager.applyQueuedRemoteInput() && manager.currentActivity->syncedPage == -1);
}
int main() {
""")
harness = harness.replace("  using Button =", "  checkRouting(input);\n  checkQueue(input);\n  using Button =")
# Remote dispatch must work on both the button board and X4 Pro with click classification enabled.
harness = harness.replace("int main() {", "void checkRemoteButtons() {")
harness += r"""
void checkPowerClicks() {
  BoardConfig::x4Pro = true;
  SETTINGS.shortPwrBtn = CrossPointSettings::PWR_CONFIRM;
  SETTINGS.doublePwrBtn = CrossPointSettings::PAGE_TURN;
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  input.beginPowerInput(false, false);
  gpio.button = HalGPIO::BTN_POWER;
  auto frame = [&](unsigned long time, bool pressed, bool held, bool released, unsigned long duration) {
    clockMs = time;
    gpio.pressed = pressed; gpio.held = held; gpio.released = released; gpio.powerHeldMs = duration;
    input.update();
  };
  frame(2000, true, true, false, 0);
  frame(2020, false, false, true, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  frame(2521, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Confirm);
  frame(2522, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  frame(3000, true, true, false, 0);
  frame(3020, false, false, true, 20);
  frame(3100, true, true, false, 0);
  frame(3120, false, false, true, 20);
  assert(input.homeButtonAction() == HomeButtonAction::NextPage);
  assert(!input.wasPowerSingleClick());
    frame(3700, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  // A long release must not become Confirm after the normal 400ms short-click limit.
  frame(4000, true, true, false, 0);
  frame(4900, false, false, true, 900);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  assert(!input.wasPowerSingleClick());
  for (unsigned long duration : {301ul, 350ul, 400ul, 401ul}) {
    frame(5000, true, true, false, 0);
    frame(5000 + duration, false, false, true, duration);
    assert(input.wasPowerSingleClick() == (duration <= 400));
    assert((input.homeButtonAction() == HomeButtonAction::Confirm) == (duration <= 400));
  }
  // A single click is still reported when Short click is Ignore.
  SETTINGS.shortPwrBtn = CrossPointSettings::IGNORE;
  frame(6000, true, true, false, 0);
  frame(6020, false, false, true, 20);
    frame(6521, false, false, false, 20);
  assert(input.wasPowerSingleClick());
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  frame(6522, false, false, false, 20);
  assert(!input.wasPowerSingleClick());
  // Configured Sleep is still dispatched separately from the single-click marker.
  SETTINGS.shortPwrBtn = CrossPointSettings::SLEEP;
  // The Paper Mono SDK reports a PMIC click with a zero hold duration.
  BoardConfig::paperMono = true;
  const unsigned long allowSleepAt = 7200;
  frame(7000, true, true, false, 0);
  frame(7020, false, false, true, 0);
  // Input was sampled during startup, but this loop reached sleep dispatch late.
  clockMs = 7201;
  dispatchSleep(input, gpio, true, allowSleepAt, 7020);
  assert(!slept);
  // The double-click wait would end after the startup sleep guard expires.
  frame(7521, false, false, false, 0);
  dispatchSleep(input, gpio, true, allowSleepAt);
  assert(!slept);
  // A fresh click after startup still sleeps after the double-click wait.
  frame(7600, true, true, false, 0);
  frame(7620, false, false, true, 0);
  dispatchSleep(input, gpio, true, allowSleepAt);
  assert(!slept);
  frame(8121, false, false, false, 0);
  dispatchSleep(input, gpio, true, allowSleepAt);
  assert(slept && !forwardedRelease);
  BoardConfig::paperMono = false;

  // Wake and restart contacts must never enter the configurable click classifier.
  SETTINGS.shortPwrBtn = CrossPointSettings::PWR_SYNC;
  for (const bool suppress : {false, true}) {
    input.beginPowerInput(suppress, true);
    frame(8200, false, true, false, 0);
    frame(8220, false, false, true, 20);
    assert(input.wasPowerReleaseConsumed());
    assert(!input.wasPowerSingleClick());
    frame(8721, false, false, false, 20);
    assert(input.homeButtonAction() == HomeButtonAction::Ignore);
    assert(!input.powerSleepClick() && !input.wasPowerSingleClick());
  }
  // A fresh press after the suppressed contact is released still dispatches normally.
  frame(9000, true, true, false, 0);
  frame(9020, false, false, true, 20);
  frame(9521, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Sync);

  SETTINGS.shortPwrBtn = CrossPointSettings::SLEEP;
  frame(10000, true, true, false, 0);
  frame(10600, false, false, true, 600);
  assert(input.powerSleepRequested() && input.wasPowerReleaseConsumed());
  assert(!input.powerSleepClick() && !input.wasPowerSingleClick());
  checkSleepDispatch(input, gpio);
}

// Single click Confirm, double click Back, hold sleeps.
void checkPowerConfirmBack() {
  using Button = MappedInputManager::Button;
  SETTINGS.shortPwrBtn = CrossPointSettings::PWR_CONFIRM;
  SETTINGS.doublePwrBtn = CrossPointSettings::PWR_BACK;
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  input.beginPowerInput(false, false);
  gpio.button = HalGPIO::BTN_POWER;
  auto frame = [&](unsigned long time, bool pressed, bool held, bool released, unsigned long duration) {
    clockMs = time;
    gpio.pressed = pressed; gpio.held = held; gpio.released = released; gpio.powerHeldMs = duration;
    input.update();
  };
  frame(2000, true, true, false, 0);
  frame(2020, false, false, true, 20);
  assert(!input.wasReleased(Button::Confirm) && !input.wasReleased(Button::Back));
  frame(2521, false, false, false, 20);
  assert(input.wasReleased(Button::Confirm) && !input.wasReleased(Button::Back));
  frame(2522, false, false, false, 20);
  assert(!input.wasReleased(Button::Confirm));
  frame(3000, true, true, false, 0);
  frame(3020, false, false, true, 20);
  frame(3100, true, true, false, 0);
  frame(3120, false, false, true, 20);
  assert(input.wasPressed(Button::Back) && input.wasReleased(Button::Back));
  assert(!input.wasReleased(Button::Confirm) && input.getHeldTime() == 0);
  frame(3700, false, false, false, 20);
  assert(!input.wasReleased(Button::Back) && !input.wasReleased(Button::Confirm));
  frame(4000, true, true, false, 0);
  frame(4600, false, true, false, 600);
  assert(input.powerSleepRequested());
  frame(4900, false, false, true, 900);
  assert(!input.wasReleased(Button::Back) && !input.wasReleased(Button::Confirm));
}

int main() {
  checkPowerConfirmBack();
  for (const bool x4Pro : {false, true}) {
    BoardConfig::x4Pro = x4Pro;
    checkRemoteButtons();
  }
  checkPowerClicks();
}
"""
main_source = (ROOT / "src/main.cpp").read_text()
# Rejected wakes must return to sleep before any frontlight restoration.
wake_validation = main_source.index("  switch (wakeupReason) {")
wake_validation_end = main_source.index("\n  }\n", wake_validation) + len("\n  }\n")
frontlight_init = main_source.index("  Frontlight.begin(")
assert wake_validation_end < frontlight_init < main_source.index("  handleSlideSwitch();", wake_validation_end)
setup_body = main_source.split("\nvoid setup() {\n", 1)[1].split("\n}\n", 1)[0]
setup_order = [setup_body.index(call) for call in (
    "  loadSettingsAndStores();", "  sleepUnlessWakeAccepted(", "  restoreFrontlight(", "  handleSlideSwitch();",
    "  setupDisplayAndFonts(resume")]
assert setup_order == sorted(setup_order)
release_guard = main_source.split("  if (mappedInputManager.wasPowerReleaseConsumed()) {", 1)[1].split(
    "  const bool powerDoubleClickEnabled =", 1)[0]
sleep_dispatch = main_source.split("  const bool awaitingClickWindow =", 1)[1].split(
    "#if FREEINK_DEVICE_PAPERMONO", 1)[0]
# This fork also sleeps from a side button or a Bluetooth remote there; neither belongs to this check.
side_sleep = sleep_dispatch.index("  // Custom X3/X4 side-button Sleep action")
side_sleep_end = sleep_dispatch.index("  // A completed long hold stays consumed", side_sleep)
sleep_dispatch = sleep_dispatch[:side_sleep] + sleep_dispatch[side_sleep_end:]
dispatch_harness = r"""
bool slept = false, forwardedRelease = false;
void enterDeepSleep() { slept = true; }
#define LOG_DBG(...) ((void)0)
bool dispatchSleep(MappedInputManager& mappedInputManager, HalGPIO& gpio,
                   bool powerDoubleClickEnabled, unsigned long allowSleepAt,
                   unsigned long loopStartTime = millis()) {
  slept = forwardedRelease = false;
  const bool powerUpOn = false;  // this fork's Power + Up shortcut, off here
  if (mappedInputManager.wasPowerReleaseConsumed()) {
""" + release_guard + "  const bool awaitingClickWindow =" + sleep_dispatch + r"""
  forwardedRelease = true;
  return false;
}
void checkSleepDispatch(MappedInputManager& input, HalGPIO& gpio) {
  dispatchSleep(input, gpio, false, 0);
  assert(slept && !forwardedRelease);
  dispatchSleep(input, gpio, true, 0);  // A long release is not a double-click candidate.
  assert(slept && !forwardedRelease);
  dispatchSleep(input, gpio, false, millis() + 1);
  assert(!slept && !forwardedRelease);  // Startup delay still consumes the release.
  input.beginPowerInput(true, true);
  input.update();
  dispatchSleep(input, gpio, false, 0);
  assert(!slept && !forwardedRelease);
  input.beginPowerInput(false, false);
  gpio.powerHeldMs = 150;
  input.update();
  dispatchSleep(input, gpio, true, 0);
  assert(!slept);  // Short click still waits for X4 Pro's double-click window.

  // HOME taps replay in one wall-clock instant but retain their capture spacing.
  gpio.held = false; gpio.released = false;
  gpio.homeKey = true;
  SETTINGS.homeButtonTapAction = static_cast<int>(HomeButtonAction::Home);
  SETTINGS.homeButtonDoubleTapAction = static_cast<int>(HomeButtonAction::ToggleFrontlight);
  const auto home = [&](uint32_t at, bool tap, bool press=false) {
    gpio.captureAt = at; gpio.homeKeyTapped = tap; gpio.homePress = press;
    input.update();
    return input.homeButtonAction();
  };
  assert(home(100, true) == HomeButtonAction::Ignore);
  assert(home(500, false, true) == HomeButtonAction::Home);
  assert(home(520, true) == HomeButtonAction::Ignore);
  assert(home(871, false) == HomeButtonAction::Home);
  assert(home(1000, true) == HomeButtonAction::Ignore);
  assert(home(1100, false, true) == HomeButtonAction::Ignore);
  assert(home(1120, true) == HomeButtonAction::ToggleFrontlight);
}
"""
harness = harness.replace("void checkRemoteButtons() {", dispatch_harness + "void checkRemoteButtons() {")
with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    (directory / "HalGPIO.h").write_text(stub)
    cpp = directory / "remote_input.cpp"
    executable = directory / "remote_input"
    cpp.write_text("#include <initializer_list>\n" + harness)
    for hook_flags in ([], ["-DCROSSPOINT_SERIAL_TEST_HOOKS"]):
        for touch in (0, 1):
            subprocess.run([
                "c++", "-std=c++20", *hook_flags, f"-DFREEINK_CAP_TOUCH={touch}", "-I", str(directory),
                "-I", str(ROOT / "src"), str(cpp), "-o", str(executable),
            ], check=True)
            subprocess.run([str(executable)], check=True)
print("Remote button input regression checks passed")
