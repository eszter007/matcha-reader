#include "DeviceShortcuts.h"

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <Logging.h>
#include <Memory.h>

#include <cstdint>
#include <utility>

#include "CrossPointSettings.h"
#include "DeepSleep.h"
#include "Globals.h"
#include "MappedInputManager.h"
#include "RenderLock.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/home/StatsSyncActivity.h"
#include "activities/settings/ClockSyncActivity.h"
#include "util/ScreenshotUtil.h"

namespace {

// A two-button shortcut: Power held together with a side button. The action runs once per
// press, and both releases that end it are swallowed so neither also runs its own action.
struct PowerCombo {
  bool armed = true;
  bool active = false;
};

// True while the combination owns this loop tick.
bool pollPowerCombo(PowerCombo& combo, const uint8_t otherButton, void (*action)()) {
  if (gpio.isPressed(HalGPIO::BTN_POWER) && gpio.isPressed(otherButton)) {
    mappedInputManager.resetPowerButtonInput();
    combo.active = true;
    if (combo.armed) {
      combo.armed = false;
      mappedInputManager.consumePowerGesture();  // the hold is the combo's, not a sleep or a click
      action();
    }
    return true;
  }
  if (!combo.active) return false;
  mappedInputManager.resetPowerButtonInput();
  // Held until both are up, so neither release reaches the screen underneath as a press of its own.
  // The Power + Up reader action (setComboAction) relies on this: the book's next tick is its only one.
  if (gpio.isPressed(HalGPIO::BTN_POWER) || gpio.isPressed(otherButton)) return true;
  const bool released = gpio.wasReleased(HalGPIO::BTN_POWER) || gpio.wasReleased(otherButton);
  combo.armed = true;
  combo.active = false;
  return released;
}

// Sync Insights & Clock from a button shortcut on any screen. Wi-Fi plus TLS need the heap that Home
// or an open book holds, so that screen is replaced when the sync's restart will bring it back. Any
// other screen stays underneath: it may reboot on exit (File Transfer, OPDS, KOReader sync, even after
// its Wi-Fi stopped), and a board that ends Wi-Fi in place must return to it.
void startStatsSyncFromShortcut() {
  if (StatsSyncActivity::isRunning() || ClockSyncActivity::isRunning()) return;
  // Over a book with a sync account, its progress sync carries the clock and Insights too.
  if (activityManager.startShortcutSync()) return;
  const auto origin = activityManager.isReaderActivity() ? StatsSyncActivity::Origin::ShortcutInReader
                                                         : StatsSyncActivity::Origin::Shortcut;
  auto sync = makeUniqueNoThrow<StatsSyncActivity>(renderer, mappedInputManager, origin, /*syncClock=*/true);
  if (!sync) {
    LOG_ERR("MAIN", "OOM: StatsSyncActivity");
    return;
  }
  if (wifiSessionEndsInRestart() && activityManager.isOnlyHomeOrReader()) {
    activityManager.replaceActivity(std::move(sync));
  } else {
    activityManager.pushActivity(std::move(sync));
  }
}

// A sync shortcut pressed over a dictionary panel, held until the panel has closed.
uint8_t deferredSyncShortcut = CrossPointSettings::SIDE_BTN_NONE;

// Runs a sync for a shortcut that carries one; false for every other action.
bool runSyncShortcut(const uint8_t action) {
  const bool isSync =
      action == CrossPointSettings::SIDE_BTN_SYNC_STATS_CLOCK || action == CrossPointSettings::SIDE_BTN_SYNC_CLOCK;
  // The sync screen would be left under the panel's next redraw, and it releases the fonts the
  // page behind the panel is drawn with.
  if (isSync && activityManager.closePanelsOverPage()) {
    deferredSyncShortcut = action;
    return true;
  }
  switch (action) {
    case CrossPointSettings::SIDE_BTN_SYNC_STATS_CLOCK:
      startStatsSyncFromShortcut();
      return true;
    case CrossPointSettings::SIDE_BTN_SYNC_CLOCK:
      if (!StatsSyncActivity::isRunning()) startClockSyncFromCombo();
      return true;
    default:
      return false;
  }
}

void runPowerComboAction(const uint8_t action) {
  if (runSyncShortcut(action)) return;
  switch (action) {
    case CrossPointSettings::SIDE_BTN_SLEEP:
      enterDeepSleep();
      return;
    case CrossPointSettings::SIDE_BTN_REFRESH:
      forceScreenRefresh();
      return;
    case CrossPointSettings::SIDE_BTN_HOME:
      activityManager.goHome();
      return;
    case CrossPointSettings::SIDE_BTN_CONFIRM:
      mappedInputManager.setComboAction(action);  // on any screen, unlike the reader actions below
      return;
    case CrossPointSettings::SIDE_BTN_SCREENSHOT: {
      RenderLock lock;
      ScreenshotUtil::takeScreenshot(renderer);
      return;
    }
    default:
      if (activityManager.isReaderActivity()) mappedInputManager.setComboAction(action);
      return;
  }
}

// Power + Up. Sleep, Refresh and the syncs run here on any screen; the reader actions are handed
// to the open book, which reads them as a side-button press once the combination is released.
void runPowerUpAction() { runPowerComboAction(SETTINGS.powerUpAction); }

void runPowerDownAction() { runPowerComboAction(SETTINGS.powerDownAction); }

}  // namespace

void toggleFrontlight() {
  if (!Frontlight.present()) return;
  const bool lightOn = !Frontlight.isOn();
  Frontlight.setOn(lightOn);
  SETTINGS.frontlightOn = lightOn ? 1 : 0;
  SETTINGS.saveToFile();
  LOG_INF("LIGHT", "Frontlight toggled %s", lightOn ? "on" : "off");
}

void forceScreenRefresh() {
  LOG_DBG("MAIN", "Manual screen refresh triggered");
  if (!activityManager.handleForcedRefresh()) {
    RenderLock lock;
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
  }
}

void startClockSyncFromCombo() {
  if (ClockSyncActivity::isRunning()) return;
  // From a book the sync returns to the book; from anywhere else it ends as the Settings row does.
  auto sync = makeUniqueNoThrow<ClockSyncActivity>(renderer, mappedInputManager, activityManager.isReaderActivity());
  if (!sync) {
    LOG_ERR("MAIN", "OOM: ClockSyncActivity");
    return;
  }
  activityManager.pushActivity(std::move(sync));
}

bool pollPowerCombos(const bool powerUpOn) {
  static PowerCombo powerDownCombo;
  static PowerCombo powerUpCombo;
  const bool powerDownOn = SETTINGS.powerDownAction != CrossPointSettings::SIDE_BTN_NONE;
  if (powerDownOn && pollPowerCombo(powerDownCombo, HalGPIO::BTN_DOWN, runPowerDownAction)) return true;
  if (powerUpOn && pollPowerCombo(powerUpCombo, HalGPIO::BTN_UP, runPowerUpAction)) return true;
  return false;
}

void handleSyncActions() {
  // Sync shortcuts: a short power click or the Home key (both arrive as a home action), or a side
  // button in a book -- outside one the side buttons navigate lists.
  const bool inBook = activityManager.isReaderActivity();
  if (mappedInputManager.homeButtonAction() == HomeButtonAction::SyncStatsClock ||
      (inBook && mappedInputManager.sideActionFired(CrossPointSettings::SIDE_BTN_SYNC_STATS_CLOCK))) {
    runSyncShortcut(CrossPointSettings::SIDE_BTN_SYNC_STATS_CLOCK);
  } else if (mappedInputManager.homeButtonAction() == HomeButtonAction::SyncClock ||
             (inBook && mappedInputManager.sideActionFired(CrossPointSettings::SIDE_BTN_SYNC_CLOCK))) {
    runSyncShortcut(CrossPointSettings::SIDE_BTN_SYNC_CLOCK);
  }

  if (deferredSyncShortcut != CrossPointSettings::SIDE_BTN_NONE && !activityManager.closePanelsOverPage()) {
    const uint8_t action = deferredSyncShortcut;
    deferredSyncShortcut = CrossPointSettings::SIDE_BTN_NONE;
    runSyncShortcut(action);
  }
}
