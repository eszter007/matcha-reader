#include "SilentRestart.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>
#include <esp_sntp.h>

#include "DeepSleep.h"
#include "Globals.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "platform/UsbSerialJtagHandoff.h"

// RTC_NOINIT survives ESP.restart() but not power loss.
RTC_NOINIT_ATTR uint32_t silentRebootMagic;
RTC_NOINIT_ATTR uint32_t silentRebootTarget;
RTC_NOINIT_ATTR uint32_t silentRebootPayload;

namespace {

constexpr uint32_t SILENT_REBOOT_MAGIC = 0xC1EAB007;
// Bit in silentRebootPayload, which is a separate word from the target above -- the two
// never share bits.
constexpr uint32_t SILENT_REBOOT_LIGHT_ON = 1U << 0;
// A power hold already consumed before the restart (see MappedInputManager::suppressPowerAfterRestart).
constexpr uint32_t SILENT_REBOOT_SUPPRESS_POWER = 1U << 1;
// The tab destination (SilentReboot::tab).
constexpr uint32_t SILENT_REBOOT_TAB_SHIFT = 8;
constexpr uint32_t SILENT_REBOOT_TAB_MASK = 0xFFU << SILENT_REBOOT_TAB_SHIFT;

#if FREEINK_CAP_TOUCH
bool finishWifiSessionWithoutRestart() {
  if (wifiSessionEndsInRestart()) return false;

  // A software reset does not cycle externally powered touch/frontlight rails.
  // Shut down the network stack in place so those peripherals retain state.
  if (esp_sntp_enabled()) {
    esp_sntp_stop();
  }
  WiFi.mode(WIFI_OFF);
  delay(100);
  LOG_DBG("MAIN", "WiFi stopped without restart on touch device");
  return true;
}
#endif

// A silent restart is internal maintenance, so the light must come back exactly
// as the user left it. SETTINGS.frontlightOn is the saved preference and
// legitimately diverges from the live state (a wake with Restore Light on Wake
// off leaves the light off while the saved "was on" preference is kept), so
// carry the live state across the reboot instead of re-deriving it from
// settings. Cleared with the magic in takeSilentReboot().
void armSilentReboot(const uint32_t target) {
  silentRebootTarget = target;
  silentRebootPayload = Frontlight.isOn() ? SILENT_REBOOT_LIGHT_ON : 0;
  if (mappedInputManager.suppressPowerAfterRestart()) silentRebootPayload |= SILENT_REBOOT_SUPPRESS_POWER;
  silentRebootMagic = SILENT_REBOOT_MAGIC;
}

// Returns instead of rebooting when sleep supersedes the reboot; callers keep
// running in that case.
void silentRestartTo(const uint32_t target, const char* targetName, const uint32_t tab = 0) {
  if (isDeepSleepStarted()) return;  // sleeping supersedes the heap-defrag reboot
  // Touch boards shut the network stack down in place instead of restarting, so their
  // externally-powered touch/frontlight rails keep their state. Sits in the shared helper so
  // every target gets it, including the settings one upstream added.
#if FREEINK_CAP_TOUCH
  if (finishWifiSessionWithoutRestart()) return;
#endif
  armSilentReboot(target);
  silentRebootPayload |= (tab << SILENT_REBOOT_TAB_SHIFT) & SILENT_REBOOT_TAB_MASK;
  LOG_DBG("MAIN", "Silent restart (target=%s)", targetName);
  // E-ink retains the previous frame until the target's first paint lands
  // (~2-3s). Without an overlay, users don't see the reboot and fire input
  // through to the new activity. On Home, Select on the default
  // selectorIndex=0 opens the most-recent book, looking like a trampoline back
  // to the reader they just exited.
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
}

}  // namespace

void silentRestart() { silentRestartTo(SILENT_REBOOT_TARGET_HOME, "home"); }

void silentRestartToReader() { silentRestartTo(SILENT_REBOOT_TARGET_READER, "reader"); }

// The section rides in the tab byte, plus one: 0 is Connectivity.
void silentRestartToSettings(const int section) {
  silentRestartTo(SILENT_REBOOT_TARGET_SETTINGS, "settings", static_cast<uint32_t>(section + 1));
}

void silentRestartToJoinNetwork() {
  if (isDeepSleepStarted()) return;
#if FREEINK_CAP_TOUCH
  // A software reset would cycle touch/frontlight rails; those boards proceed
  // into Join Network without the fresh-heap reboot (return, don't stop WiFi —
  // this runs on the way *in*, unlike the exit-time silentRestart()).
  if (BoardConfig::hasTouch()) return;
#endif
  armSilentReboot(SILENT_REBOOT_TARGET_JOIN_NETWORK);
  LOG_DBG("MAIN", "Silent restart (target=join-network)");
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
}

void silentRestartToHomeTab(const int homeTab) {
  silentRestartTo(SILENT_REBOOT_TARGET_TAB, "tab", static_cast<uint32_t>(homeTab));
}

void silentRestartToLibraryTab(const int libraryTab) {
  silentRestartTo(SILENT_REBOOT_TARGET_TAB, "library tab",
                  SILENT_REBOOT_LIBRARY_TAB_BASE + static_cast<uint32_t>(libraryTab));
}

void silentRestartToOpdsServers() {
  silentRestartTo(SILENT_REBOOT_TARGET_TAB, "opds servers", SILENT_REBOOT_OPDS_SERVERS);
}

void silentRestartToTranslation() {
  if (isDeepSleepStarted()) return;  // sleeping supersedes the heap-defrag reboot
  armSilentReboot(SILENT_REBOOT_TARGET_TRANSLATE);
  LOG_DBG("MAIN", "Silent restart (target=translate)");
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
}

void restartToHomeAfterStorageHandoff() {
  if (isDeepSleepStarted()) return;  // sleeping supersedes the storage handoff reboot
  armSilentReboot(SILENT_REBOOT_TARGET_HOME);
  LOG_DBG("MAIN", "Restart after storage handoff (target=home)");
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  handoffUsbOtgToSerialJtag();
  ESP.restart();
}

bool wifiSessionEndsInRestart() {
#if FREEINK_CAP_TOUCH
  return !BoardConfig::hasTouch();
#else
  return true;
#endif
}

// Read-and-clear so a panic later in setup() doesn't loop into silent reboot.
// Bound the target range too — RTC_NOINIT memory is uninitialized on cold boot.
SilentReboot takeSilentReboot() {
  const bool isSilentReboot = (silentRebootMagic == SILENT_REBOOT_MAGIC);
  const uint32_t target = (isSilentReboot && silentRebootTarget <= SILENT_REBOOT_TARGET_MAX) ? silentRebootTarget : 0;
  const bool lightOn = isSilentReboot && (silentRebootPayload & SILENT_REBOOT_LIGHT_ON) != 0;
  const uint32_t tab = isSilentReboot ? (silentRebootPayload & SILENT_REBOOT_TAB_MASK) >> SILENT_REBOOT_TAB_SHIFT : 0;
  const bool suppressPower = isSilentReboot && (silentRebootPayload & SILENT_REBOOT_SUPPRESS_POWER) != 0;
  silentRebootMagic = 0;
  silentRebootTarget = 0;
  silentRebootPayload = 0;
  return {isSilentReboot, target, tab, lightOn, suppressPower};
}
