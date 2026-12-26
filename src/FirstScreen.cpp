#include "FirstScreen.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalStorage.h>

#include <memory>
#include <string>
#include <utility>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "DeepSleep.h"
#include "Globals.h"
#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/reader/EpubReaderTranslationActivity.h"
#include "activities/settings/SdFirmwareUpdateActivity.h"
#include "activities/settings/SettingsSection.h"
#include "components/HomeTabBar.h"
#include "components/LibraryTabs.h"

namespace {

// How the first screen after this boot may paint.
struct FirstPaint {
  bool allowFastInitialReaderRefresh = false;
  bool cleanInitialHome = false;
};

FirstPaint prepareBootFrame(const BootResume resume) {
  FirstPaint firstPaint;
  switch (resume) {
    case BootResume::Silent:
      // Splash skipped: openFirstScreen() picks the target activity; the
      // panel keeps showing the pre-reboot popup until that first paint lands.
      break;
    case BootResume::SplashlessWake:
      // One-shot flag: re-arm the splash for the next ordinary boot. Save
      // before any painting so a hang in the blocking paint path can't strand
      // us in a splashless-with-no-frame loop on the next boot.
      APP_STATE.showBootScreen = true;
      APP_STATE.saveToFile();
      if (loadSleepFrameBuffer()) {
        if (gpio.deviceIsX3()) {
          // begin() clears the X3 controller RAM, so restore the saved frame as
          // the baseline for the first reader paint without refreshing the panel.
          renderer.cleanupGrayscaleWithFrameBuffer();
          firstPaint.allowFastInitialReaderRefresh = true;
        } else {
          // The sleep image is still on the glass; drivers that track the glass draw the first
          // frame from it instead of from white. Quick Resume leaves it in night polarity.
          display.setInverted(SETTINGS.screenInverted != 0);
          display.setGlassFrame(display.getFrameBuffer());
        }
      } else {
        // With the fading fix the X3 wake refresh is not promoted to HALF, and
        // controller RAM is white; clean the retained sleep image on the first Home paint.
        firstPaint.cleanInitialHome = true;
      }
      break;
    case BootResume::Splash:
      activityManager.goToBoot();
#if FREEINK_DEVICE_EEGO_A4
      // The A4 splash logo otherwise shows through the first Home selection.
      firstPaint.cleanInitialHome = BoardConfig::isEegoA4();
#endif
      break;
  }
  return firstPaint;
}

// Left a Wi-Fi screen for another tab: land on that tab, not Home.
void openTabAfterSilentReboot(const uint32_t silentRebootTab) {
  if (silentRebootTab == SILENT_REBOOT_OPDS_SERVERS) {
    activityManager.goToOpdsServers();
  } else if (silentRebootTab >= SILENT_REBOOT_LIBRARY_TAB_BASE &&
             silentRebootTab < SILENT_REBOOT_LIBRARY_TAB_BASE + static_cast<uint32_t>(LibraryTabs::count())) {
    LibraryTabs::activate(static_cast<int>(silentRebootTab - SILENT_REBOOT_LIBRARY_TAB_BASE));
  } else if (silentRebootTab < static_cast<uint32_t>(HomeTab::Count) &&
             silentRebootTab != static_cast<uint32_t>(HomeTab::Home)) {
    HomeTabBar::activate(static_cast<HomeTab>(silentRebootTab), HomeTab::Count);
  } else {
    activityManager.goHome();
  }
}

}  // namespace

void openFirstScreen(const BootResume resume, const SilentReboot& silentReboot, const bool recoveryFirmwareMode,
                     const bool rebootedFromPanic) {
  const FirstPaint firstPaint = prepareBootFrame(resume);

  // Consume (read + delete) the pending-translation stash BEFORE routing so a parse/boot problem
  // later can never replay a stale translation on some future silent reboot.
  std::string translateStashText;
  if (resume == BootResume::Silent && silentReboot.target == SILENT_REBOOT_TARGET_TRANSLATE) {
    translateStashText = Storage.readFile(translateStashPath().c_str()).c_str();
    Storage.remove(translateStashPath().c_str());
  }
  // Output polarity is resolved per render by ActivityManager (night mode
  // inverts only the reading surfaces), so nothing to restore here.

  const bool isSharedBackPower = (BoardConfig::ACTIVE.input.back == BoardConfig::ACTIVE.input.power &&
                                  BoardConfig::ACTIVE.input.back != BoardConfig::PIN_UNASSIGNED);
  if (recoveryFirmwareMode) {
    // Skip normal home/reader routing: jump straight into the SD firmware picker.
    activityManager.replaceActivity(
        std::make_unique<SdFirmwareUpdateActivity>(renderer, mappedInputManager, /*recoveryMode=*/true));
  } else if (rebootedFromPanic) {
    // If we rebooted from a panic, go to crash report screen to show the panic info
    activityManager.goToCrashReport();
  } else if (resume == BootResume::Silent && silentReboot.target == SILENT_REBOOT_TARGET_TRANSLATE &&
             !translateStashText.empty()) {
    // Restarted specifically to run a translation on a pristine heap (the TLS/WiFi heap gates
    // failed mid-session; see EpubReaderTranslationActivity::stashAndRestart). The stash was
    // read and deleted before the routing chain. On exit the activity silent-restarts to the
    // reader, which resumes the open book through the normal target=reader path above.
    activityManager.replaceActivity(std::make_unique<EpubReaderTranslationActivity>(
        renderer, mappedInputManager, std::move(translateStashText), "", /*resumedAfterRestart=*/true));
  } else if (resume == BootResume::Silent &&
             (silentReboot.target == SILENT_REBOOT_TARGET_READER ||
              silentReboot.target == SILENT_REBOOT_TARGET_TRANSLATE) &&
             !APP_STATE.openEpubPath.empty()) {
    // Plain reader resume -- also the fallback for a translate target whose stash was
    // missing/unreadable: land back in the book rather than home.
    activityManager.goToReader(APP_STATE.openEpubPath);
  } else if (resume == BootResume::Silent && silentReboot.target == SILENT_REBOOT_TARGET_TAB) {
    openTabAfterSilentReboot(silentReboot.tab);
  } else if (resume == BootResume::Silent && silentReboot.target == SILENT_REBOOT_TARGET_JOIN_NETWORK) {
    // Rebooted on the way *into* File Transfer > Join Network for a fresh heap;
    // resume that flow directly instead of landing on home.
    activityManager.goToJoinNetwork();
  } else if (resume == BootResume::Silent && silentReboot.target == SILENT_REBOOT_TARGET_SETTINGS) {
    // Back out of the WiFi rows (or Sync Stats) and the user is where they left off, not on Home.
    const bool known = silentReboot.tab >= 1 && silentReboot.tab <= SETTINGS_SECTION_COUNT;
    activityManager.goToSettings(known ? static_cast<SettingsSection>(silentReboot.tab - 1)
                                       : SettingsSection::Connectivity);
  } else if (resume == BootResume::Silent) {
    // target == home (or reader with no open book): land on home — don't fall
    // through to the sleep-wake "resume reader" logic, which fires on stale
    // openEpubPath + lastSleepFromReader from a prior session.
    activityManager.goHome();
  } else if (APP_STATE.openEpubPath.empty() || !APP_STATE.lastSleepFromReader ||
             (!isSharedBackPower && mappedInputManager.isPressed(MappedInputManager::Button::Back)) ||
             APP_STATE.readerActivityLoadCount > 0) {
    // Boot to home screen if no book is open, last sleep was not from reader, back button is held, or reader activity
    // crashed (indicated by readerActivityLoadCount > 0)
    activityManager.goHome(HomeMenuItem::NONE, firstPaint.cleanInitialHome);
  } else {
    // Clear app state to avoid getting into a boot loop if the epub doesn't load
    const auto path = APP_STATE.openEpubPath;
    APP_STATE.openEpubPath = "";
    APP_STATE.readerActivityLoadCount++;
    APP_STATE.saveToFile();
    activityManager.goToReader(path, firstPaint.allowFastInitialReaderRefresh);
  }
}
