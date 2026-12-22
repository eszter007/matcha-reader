#include "PageTurnerHost.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <Logging.h>
#include <WiFi.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>

#include "CrossPointSettings.h"
#include "DeviceShortcuts.h"
#include "Globals.h"
#include "KOReaderCredentialStore.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"

namespace pageturner {
namespace {

std::atomic<bool> cpuHeld{false};

// Sleep or Refresh from a remote, run later in loop(): deliver() is called inside
// bleturner::tick(), and sleep stops the radio. Main loop only.
bleturner::Action pendingAction = bleturner::Action::None;

bleturner::Heap heap() {
  const auto h = HalMemory::getInternalHeap();
  return {h.freeBytes, h.largestBlockBytes};
}

// Runs on the radio's start task. Only TRIES the render lock: the render task can hold it through a
// chapter build that is waiting for this very radio.
bool releaseCaches() {
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) return false;
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  return true;
}

bool deliver(const bleturner::Action action) {
  switch (action) {
    case bleturner::Action::NextPage:
      return activityManager.remoteTurn(true, false);
    case bleturner::Action::PrevPage:
      return activityManager.remoteTurn(false, false);
    case bleturner::Action::NextChapter:
      return activityManager.remoteTurn(true, true);
    case bleturner::Action::PrevChapter:
      return activityManager.remoteTurn(false, true);
    case bleturner::Action::Confirm:
      return activityManager.remoteClick(RemoteButton::Confirm);
    case bleturner::Action::Back:
      return activityManager.remoteClick(RemoteButton::Back);
    case bleturner::Action::ReaderMenu:
      return activityManager.remoteShortcut(RemoteShortcut::ReaderMenu);
    case bleturner::Action::SaveQuote:
      return activityManager.remoteShortcut(RemoteShortcut::SaveQuote);
    case bleturner::Action::Bookmark:
      return activityManager.remoteShortcut(RemoteShortcut::Bookmark);
    case bleturner::Action::Footnotes:
      return activityManager.remoteShortcut(RemoteShortcut::Footnotes);
    case bleturner::Action::Dictionary:
      return activityManager.remoteShortcut(RemoteShortcut::Dictionary);
    case bleturner::Action::Sleep:
    case bleturner::Action::Refresh:
      if (pendingAction != bleturner::Action::Sleep) pendingAction = action;
      return true;
    case bleturner::Action::ToggleLight:
      toggleFrontlight();
      return true;
    case bleturner::Action::NightMode:
      SETTINGS.screenInverted = SETTINGS.screenInverted ? 0 : 1;
      SETTINGS.saveToFile();
      activityManager.requestUpdate();
      return true;
    case bleturner::Action::Sync:
      return KOREADER_STORE.hasCredentials() && activityManager.remoteSync();
    case bleturner::Action::None:
      return false;
  }
  return false;
}

bool yieldForRadio() { return true; }        // the reader keeps no parser alive between pages
bool fileTransferActive() { return false; }  // file transfer is a screen of its own: the radio is off there
void restartIntoBook() { silentRestartToReader(); }

// The radio needs a steady clock while it is up or changing state.
void holdFullSpeed(const bool hold) {
  cpuHeld.store(hold);
  if (hold) powerManager.setPowerSaving(false);
}

void log(const bool error, const char* format, va_list args) {
#ifdef ENABLE_SERIAL_LOG
  if (!error && LOG_LEVEL < 1) return;
  char line[160];
  vsnprintf(line, sizeof(line), format, args);
  logPrintf(error ? "ERR" : "INF", "BLE", "%s", line);
#else
  (void)error;
  (void)format;
  (void)args;
#endif
}

const bleturner::Host host{heap,          releaseCaches, deliver, yieldForRadio, fileTransferActive, restartIntoBook,
                           holdFullSpeed, log,           nullptr};

}  // namespace

void begin() { bleturner::begin(host, SETTINGS.ble); }

bool tick() {
  bleturner::Scene scene{};
  // Home counts only for builds whose radio may start there (the S3 profile, RadioPolicy.h).
  const bool homeShown = activityManager.isForegroundHomeShown();
  const bool remoteContext = activityManager.isRemoteReaderContext();
  scene.where = remoteContext ? bleturner::Where::Reader
                : homeShown   ? bleturner::Where::Home
                              : bleturner::Where::Elsewhere;
  scene.visit = activityManager.visit();
  scene.pageShown = homeShown || remoteContext;
  scene.storageBusy = activityManager.requiresExclusiveStorageLoop();
  scene.wifiOn = WiFi.getMode() != WIFI_MODE_NULL;
  return bleturner::tick(scene) | activityManager.applyQueuedRemoteInput();
}

bool takePending(const bleturner::Action action) {
  if (pendingAction != action) return false;
  pendingAction = bleturner::Action::None;
  return true;
}

bool holdsCpu() { return cpuHeld.load(); }

}  // namespace pageturner
