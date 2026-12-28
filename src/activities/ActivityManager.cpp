#include "ActivityManager.h"

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalPowerManager.h>
#include <Memory.h>
#include <VectorFontSupport.h>

#include <algorithm>

#include "Activity.h"
#include "CrossPointSettings.h"
#include "HapticFeedback.h"
#include "OpdsServerStore.h"
#include "SdCardFontSystem.h"
#include "boot_sleep/BootActivity.h"
#include "boot_sleep/SleepActivity.h"
#include "browser/OpdsBookBrowserActivity.h"
#include "components/HeaderBackTapTarget.h"
#include "components/UiAppHelpers.h"
#include "home/CrashActivity.h"
#include "home/FileBrowserActivity.h"
#include "home/HomeActivity.h"
#include "home/ReadingStatsActivity.h"
#include "library/CoverLibraryActivity.h"
#include "library/LibraryListActivity.h"
#include "network/CrossPointWebServerActivity.h"
#include "network/UsbDriveActivity.h"
#include "plugins/PluginCatalogActivity.h"
#include "reader/ReaderActivity.h"
#include "reader/RemoteTurnGate.h"
#include "settings/OpdsServerListActivity.h"
#include "settings/SettingsListActivity.h"
// Upstream also includes BmpViewerActivity.h here; Matcha's consolidated reader owns BMP
// viewing (ReaderActivity::onGoToBmpViewer), so nothing in this file references it.
#include "util/FrontlightPanelActivity.h"
#if CROSSPOINT_DESSEN_APPS
#include "plugins/DessenAppActivity.h"
#include "util/PluginEvents.h"
#include "util/PluginLocations.h"
#endif
#include "util/FullScreenMessageActivity.h"

static portMUX_TYPE activityManagerSpinlock = portMUX_INITIALIZER_UNLOCKED;

namespace {
// The Home entry to select when Home opens from this screen.
HomeMenuItem homeItemFor(const ScreenKind kind) {
  switch (kind) {
    case ScreenKind::FileBrowser:
      return HomeMenuItem::FILE_BROWSER;
    case ScreenKind::Library:
      return HomeMenuItem::LIBRARY;
    case ScreenKind::Plugins:
      return HomeMenuItem::PLUGINS;
    case ScreenKind::OpdsBrowser:
      return HomeMenuItem::OPDS_BROWSER;
    case ScreenKind::FileTransfer:
    case ScreenKind::NetworkModeSelection:
      return HomeMenuItem::FILE_TRANSFER;
    case ScreenKind::Settings:
      return HomeMenuItem::SETTINGS_MENU;
    default:
      return HomeMenuItem::NONE;
  }
}

bool isHomeScreen(const ScreenKind kind) { return kind == ScreenKind::Home || kind == ScreenKind::HomeLauncher; }

// Screens where a tap on the status bar opens the light panel.
bool opensLightPanelFromStatusBar(const ScreenKind kind) {
  return kind == ScreenKind::Home || kind == ScreenKind::FileBrowser || kind == ScreenKind::Settings ||
         kind == ScreenKind::NetworkModeSelection;
}
}  // namespace

ActivityManager::ActivityManager(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : renderer(renderer), mappedInput(mappedInput) {
  RenderLock::createMutex();
  stackActivities.reserve(10);
}

ActivityManager::~ActivityManager() { assert(false); /* should never be called */ }

void ActivityManager::begin() {
#if defined(configNUM_CORES) && configNUM_CORES > 1
  constexpr BaseType_t renderTaskCore = 1;
#else
  constexpr BaseType_t renderTaskCore = 0;
#endif
#if CROSSPOINT_VECTOR_FONTS
  // FreeType rasterization runs on this task, and the deepest observed chain
  // is a glyph fault DURING LAYOUT: expat + parser + line-layout frames
  // (~3.5KB on Xtensa) with the scan converter's FT_RENDER_POOL_SIZE (4KB)
  // stack-resident band pool on top — a measured ~8KB peak that trips the
  // canary on an 8KB stack. Vector-font boards all have PSRAM-class RAM.
  constexpr uint32_t renderTaskStackBytes = 16384;
#else
  constexpr uint32_t renderTaskStackBytes = 8192;
#endif
  xTaskCreatePinnedToCore(&renderTaskTrampoline, "ActivityManagerRender",
                          renderTaskStackBytes,  // Stack size
                          this,                  // Parameters
                          1,                     // Priority
                          &renderTaskHandle,     // Task handle
                          renderTaskCore  // Keep long renders/cover decodes off CPU 0's idle watchdog when available
  );
  assert(renderTaskHandle != nullptr && "Failed to create render task");
}

void ActivityManager::renderTaskTrampoline(void* param) {
  auto* self = static_cast<ActivityManager*>(param);
  self->renderTaskLoop();
}

void ActivityManager::renderTaskLoop() {
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Acquire the lock before reading currentActivity to avoid a TOCTOU race
    // where the main task deletes the activity between the null-check and render().
    RenderLock lock;
    if (currentActivity) {
      HalPowerManager::Lock powerLock;  // Ensure we don't go into low-power mode while rendering
      // Night mode is a global output polarity applied to every activity.
      // The sleep screen forces normal polarity itself (SleepActivity).
      display.setInverted(SETTINGS.screenInverted != 0);
      syncGlyphSlab();
      const uint32_t renderingVisit = screenVisit;
#if CROSSPOINT_GRAY_UI
      // Frames this render shows go out as 16-level images.
      const bool grayFrame = currentActivity->wantsGrayFrame() && renderer.beginGrayFrame();
#endif
      currentActivity->render(std::move(lock));
#if CROSSPOINT_GRAY_UI
      if (grayFrame) renderer.endGrayFrame();
#endif
      paintedVisit.store(renderingVisit, std::memory_order_release);
    }
    // Notify any task blocked in requestUpdateAndWait() that the render is done.
    TaskHandle_t waiter = nullptr;
    taskENTER_CRITICAL(&activityManagerSpinlock);
    waiter = waitingTaskHandle;
    waitingTaskHandle = nullptr;
    taskEXIT_CRITICAL(&activityManagerSpinlock);
    if (waiter) {
      xTaskNotify(waiter, 1, eIncrement);
    }
  }
}

void ActivityManager::loop() {
#if CROSSPOINT_VECTOR_FONTS
  if (sdFontSystem.uiTtfFailed()) {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held()) {
      sdFontSystem.recoverUiFont(renderer);
      refreshSharedUiThemeTokens(makeUiTarget(renderer));
      requestUpdate();
    }
  }
#endif
  if (mappedInput.consumeSuppressedRelease()) return;

#if CROSSPOINT_DESSEN_APPS
  // A launch-mode plugin-event handler asked to open its app (see PluginEvents).
  // Only when idle between screen changes, so it stacks cleanly over whatever is
  // on top; the app's queued event(s) wait in its app-events.jsonl to be read.
  if (pendingAction == PendingAction::None && SETTINGS.pluginsEnabled &&
      !(currentActivity && currentActivity->requiresExclusiveStorageLoop())) {
    std::string launch = pluginevents::takePendingLaunch();
    if (!launch.empty()) {
      auto app = Storage.exists(launch.c_str()) ? makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, launch)
                                                : nullptr;
      if (app) {
        pushActivity(std::move(app));
        return;
      }
      LOG_ERR("DSN", "Event app missing or OOM: %s", launch.c_str());
      pluginevents::skipNextEndOfBookReplacement(launch);
      requestUpdate();  // the reader may have left its page for the app
    }
  }
#endif

  if (currentActivity && currentActivity->requiresExclusiveStorageLoop()) {
    currentActivity->loop();
    // An exclusive-storage activity must restart rather than navigate away:
    // processing a pending action here could re-enable filesystem users while
    // the USB host still owns the raw SD card.
    if (requestedUpdate.exchange(false) && renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
    return;
  }

  // Radio shutdown can defer a screen change after the outgoing activity has released its resources.
  if (currentActivity && pendingAction == PendingAction::None) {
    // Before anything below waits on the RenderLock: going home pops the reader, which blocks until
    // the render task's background work ends. Buttons alone are seen by the reader itself; the Home
    // key and touch never reach it.
    if (auto* reader = foregroundReader(); reader && (mappedInput.wasAnyPressed() || mappedInput.wasTouchActivity())) {
      reader->interruptBackgroundWork();
    }
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
    // Reading screens only.
    if (SETTINGS.edgeLightSwipes && mappedInput.hasTouch() && Frontlight.present() && foregroundReader()) {
      edgeLightSlide.update(mappedInput, renderer);
    } else {
      edgeLightSlide.cancel(mappedInput);
    }
#endif
    if (currentActivity->kind() != ScreenKind::Home && mappedInput.wasHomeGesture()) {
      if (currentActivity->handleHomeGesture()) {
        return;
      }
      goHome();
      return;
    }

    // Tap-first control-center entry: a tap on the status-bar band of the
    // top-level tab screens opens it, mirroring the top-edge swipe (which some
    // panels' etched glass makes unreliable). The reader keeps its clean page
    // (no status bar there to tap). Touch boards only, like the swipe itself.
    bool statusBarTap = false;
    if (mappedInput.hasTouch() && opensLightPanelFromStatusBar(currentActivity->kind())) {
      int tx = 0;
      int ty = 0;
      // The header back button shares this band; its taps stay Back.
      statusBarTap = mappedInput.wasScreenTapped(tx, ty) && ty < 44 && !HeaderBackTapTarget::contains(tx, ty);
    }
    const bool lightPanelRequested = statusBarTap || mappedInput.wasLightPanelGesture();
    if (lightPanelRequested && currentActivity->kind() == ScreenKind::LightPanel) {
      popActivity();
      return;
    }
    // Only boards whose frontlight was detected get the panel.
    if (lightPanelRequested && Frontlight.present()) {
      haptic_feedback::touchAction();
      pushActivity(std::make_unique<FrontlightPanelActivity>(renderer, mappedInput));
      return;
    }

    // The EEGO A4's fast waveform ghosts and menus never ask for anything else, so their screens
    // get a cleaning HALF pass at the reader's Refresh Frequency. The reader keeps its own count.
    {
      const int every = SETTINGS.refreshFrequency == CrossPointSettings::REFRESH_NEVER
                            ? 0
                            : std::min(SETTINGS.getRefreshFrequency(), 255);
      renderer.setFastRefreshCleanup(BoardConfig::isEegoA4() && !isReaderActivity() ? static_cast<uint8_t>(every) : 0);
    }

    // Note: do not hold a lock here, the loop() method must be responsible for acquire one if needed.
    // Not while leaving: a reader that let go of its book for a sync would close itself and drop
    // the sync, and the page turner can hold a screen change over several passes.
    // cppcheck-suppress knownConditionTrueFalse ; activity callbacks above can set pendingAction
    if (pendingAction == PendingAction::None) currentActivity->loop();
  }

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  // A screen change or sleep ends a slide in progress and saves its level,
  // including a change the activity requested in this pass.
  if (pendingAction != PendingAction::None) edgeLightSlide.cancel(mappedInput);
#endif

  while (pendingAction != PendingAction::None) {
    // The page turner's radio gives its heap back before the next screen allocates. Its teardown
    // can span loop passes and runs outside the render lock.
    if (pendingAction != PendingAction::ReplaceForSleep &&
        !bleturner::beforeScreenChange(
            0, pendingActivity ? pendingActivity->isReaderActivity() : !pendingReaderPath.empty())) {
      return;
    }
    if (pendingAction == PendingAction::Pop) {
      RenderLock lock;

      if (!currentActivity) {
        // Should never happen in practice
        LOG_ERR("ACT", "Pop set but currentActivity is null; ignoring pop request");
        pendingAction = PendingAction::None;
        continue;
      }

      mappedInput.discardBufferedTouch();
      ++screenVisit;
      ActivityResult pendingResult = std::move(currentActivity->result);

      // A missing book can pop the reader before it paints over the A4 splash.
      const bool cleanHome = BoardConfig::isEegoA4() && stackActivities.empty() && currentActivity->isReaderActivity();
      exitActivity(lock);
      pendingAction = PendingAction::None;

      if (stackActivities.empty()) {
        LOG_DBG("ACT", "No more activities on stack, going home");
        lock.unlock();  // goHome may acquire its own lock
        goHome(HomeMenuItem::NONE, cleanHome);
        continue;  // Will launch goHome immediately

      } else {
        currentActivity = std::move(stackActivities.back());
        stackActivities.pop_back();
        LOG_DBG("ACT", "Popped from activity stack, new size = %zu", stackActivities.size());
        // Handle result if necessary
        if (currentActivity->resultHandler) {
          LOG_DBG("ACT", "Handling result for popped activity");

          // Move it here to avoid the case where handler calling another startActivityForResult()
          auto handler = std::move(currentActivity->resultHandler);
          currentActivity->resultHandler = nullptr;
          lock.unlock();  // Handler may acquire its own lock
          handler(pendingResult);
        }

        // Request an update to ensure the popped activity gets re-rendered
        // cppcheck-suppress knownConditionTrueFalse ; the result handler can set pendingAction
        if (pendingAction == PendingAction::None) {
          requestUpdate();
        }

        // Handler may request another pending action, we will handle it in the next loop iteration
        continue;
      }

    } else if (pendingActivity || !pendingReaderPath.empty()) {
      // A pushed activity comes from the input loop. Do not stall that loop behind a long render
      // tail (for example SD-backed glyph prewarming); leave the request pending and retry it on
      // the next tick instead.
      if (pendingAction == PendingAction::Push) {
        RenderLock lock{RenderLock::Try{}};
        if (!lock.held()) break;

        stackActivities.push_back(std::move(currentActivity));
        // The parent's header back rect must not route taps on the pushed screen.
        HeaderBackTapTarget::clear();
        LOG_DBG("ACT", "Pushed to activity stack, new size = %zu", stackActivities.size());
        mappedInput.discardBufferedTouch();
        ++screenVisit;
        pendingAction = PendingAction::None;
        currentActivity = std::move(pendingActivity);

        lock.unlock();  // onEnter may acquire its own lock
        currentActivity->onEnter();
        continue;
      }

      if (currentActivity &&
          (pendingAction == PendingAction::Replace || pendingAction == PendingAction::ReplaceForSleep)) {
        currentActivity->onLeaving();
      }
      RenderLock lock;
      if (pendingAction == PendingAction::Replace || pendingAction == PendingAction::ReplaceForSleep) {
        // Destroy the current activity
        exitActivity(lock);
        // Clear the stack
        while (!stackActivities.empty()) {
          stackActivities.back()->onExit();
          stackActivities.pop_back();
        }
        if (!pendingActivity) {
          pendingActivity =
              ReaderActivity::create(renderer, mappedInput, std::move(pendingReaderPath), pendingReaderFastRefresh);
          pendingReaderPath.clear();
          if (!pendingActivity) {
            LOG_ERR("ACT", "OOM: reader activity");
            pendingActivity = std::make_unique<HomeActivity>(renderer, mappedInput, HomeMenuItem::NONE, false);
          }
        }
      } else if (pendingAction == PendingAction::Push) {
        // Move current activity to stack
        stackActivities.push_back(std::move(currentActivity));
        // The parent's header back rect must not route taps on the pushed
        // screen (which may draw no header of its own).
        HeaderBackTapTarget::clear();
        LOG_DBG("ACT", "Pushed to activity stack, new size = %zu", stackActivities.size());
      }
      mappedInput.discardBufferedTouch();
      ++screenVisit;
      pendingAction = PendingAction::None;
      currentActivity = std::move(pendingActivity);

      lock.unlock();  // onEnter may acquire its own lock
      currentActivity->onEnter();

      // onEnter may request another pending action, we will handle it in the next loop iteration
      continue;
    }
  }

  if (requestedUpdate.exchange(false)) {
    // Using direct notification to signal the render task to update
    // Increment counter so multiple rapid calls won't be lost
    if (renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
  }
}

void ActivityManager::exitActivity(const RenderLock& lock) {
  // Note: lock must be held by the caller
  if (currentActivity) {
    currentActivity->onExit();
    currentActivity.reset();
  }
  // The outgoing screen's header back button must not eat taps on the next
  // screen; the next header draw re-records it.
  HeaderBackTapTarget::clear();
}

void ActivityManager::replaceActivity(std::unique_ptr<Activity>&& newActivity) {
  mappedInput.resetHomeButtonInput();
  pendingReaderPath.clear();
  // Note: no lock here, this is usually called by loop() and we may run into deadlock
  if (currentActivity) {
    noteReaderResidue(*newActivity);
    // Defer launch if we're currently in an activity, to avoid deleting the current activity
    // leading to the "delete this" problem
    pendingActivity = std::move(newActivity);
    pendingAction = PendingAction::Replace;
  } else {
    // No current activity, safe to launch immediately
    mappedInput.discardBufferedTouch();
    currentActivity = std::move(newActivity);
    currentActivity->onEnter();
  }
}

void ActivityManager::noteReaderResidue(const Activity& next) {
  // Menu screens refresh FAST, which cannot clear a reader page (see goHome). Home scrubs itself,
  // but a key press drops that pass, so the first other screen after a book takes it instead,
  // unless a HALF/FULL pass already ran. Sleep and readers pick their own waveform.
  readerResidueOwed = readerResidueOwed || currentActivity->isReaderActivity();
  if (!readerResidueOwed || next.kind() == ScreenKind::Home || next.kind() == ScreenKind::Sleep) return;
  if (!next.isReaderActivity() && renderer.panelHasResidue()) renderer.promoteNextRefresh(HalDisplay::HALF_REFRESH);
  readerResidueOwed = false;
}

void ActivityManager::goToFileTransfer() {
  auto activity = makeUniqueNoThrow<CrossPointWebServerActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "Not enough memory to open File Transfer");
    return;
  }
  replaceActivity(std::move(activity));
}

#if CROSSPOINT_DESSEN_APPS
bool ActivityManager::openPluginTab(const plugintabs::Tab tab) {
  std::string path = plugintabs::appPath(tab);
  if (path.empty()) return false;
  auto app = makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, std::move(path), /*homeLauncher=*/false,
                                                  /*insightsTab=*/tab == plugintabs::Tab::Insights);
  if (!app) {
    LOG_ERR("ACT", "OOM: plugin app");
    return false;
  }
  replaceActivity(std::move(app));
  return true;
}
#endif

void ActivityManager::goToFlashcards() {
#if CROSSPOINT_DESSEN_APPS
  if (openPluginTab(plugintabs::Tab::Flashcards)) return;
#endif
  goHome();
}

void ActivityManager::goToReadingStats() {
#if CROSSPOINT_DESSEN_APPS
  if (openPluginTab(plugintabs::Tab::Insights)) return;
#endif
  goToBuiltInReadingStats();
}

void ActivityManager::goToBuiltInReadingStats() {
  replaceActivity(std::make_unique<ReadingStatsActivity>(renderer, mappedInput));
}

void ActivityManager::goToJoinNetwork() {
  // Post heap-defrag reboot: enter the web-server activity straight in Join
  // Network mode (skips mode selection, does not reboot again).
  auto activity = makeUniqueNoThrow<CrossPointWebServerActivity>(renderer, mappedInput, /*startInJoinNetwork=*/true);
  if (!activity) {
    LOG_ERR("ACT", "OOM: file transfer activity");
    return;
  }
  replaceActivity(std::move(activity));
}

void ActivityManager::goToUsbDrive() {
#if FREEINK_CAP_USB_MSC
  auto activity = makeUniqueNoThrow<UsbDriveActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: USB Drive activity");
    return;
  }
  replaceActivity(std::move(activity));
#else
  LOG_ERR("ACT", "USB Drive requested in a build without USB Drive capability");
#endif
}

void ActivityManager::goToSettings(const SettingsSection openSection) {
  replaceActivity(std::make_unique<SettingsListActivity>(renderer, mappedInput, openSection));
}

void ActivityManager::goToFileBrowser(std::string path, const bool fromLibrary) {
  replaceActivity(std::make_unique<FileBrowserActivity>(renderer, mappedInput, std::move(path),
                                                        FileBrowserActivity::Mode::Books, fromLibrary));
}

bool ActivityManager::goToLibrary(const int initialTab) {
  // Two screens behind one entry (SETTINGS.libraryView): this fork's cover grid, or upstream's
  // indexed list. Built through separate makeUniqueNoThrow calls rather than one unique_ptr<Activity>
  // so each keeps its own concrete type at the allocation, and a null is reported before
  // replaceActivity() sees it.
  if (SETTINGS.libraryView == CrossPointSettings::LIBRARY_VIEW_LIST) {
    auto activity = makeUniqueNoThrow<LibraryListActivity>(renderer, mappedInput, initialTab);
    if (!activity) {
      LOG_ERR("ACT", "OOM: library list activity");
      return false;
    }
    replaceActivity(std::move(activity));
    return true;
  }
  auto activity = makeUniqueNoThrow<CoverLibraryActivity>(renderer, mappedInput, initialTab);
  if (!activity) {
    LOG_ERR("ACT", "OOM: cover library activity");
    return false;
  }
  replaceActivity(std::move(activity));
  return true;
}

void ActivityManager::goToBrowser() {
  const auto& servers = OPDS_STORE.getServers();
  // Skip the server picker when there's only one server configured
  if (servers.size() == 1) {
    replaceActivity(std::make_unique<OpdsBookBrowserActivity>(renderer, mappedInput, servers[0]));
  } else {
    replaceActivity(std::make_unique<OpdsServerListActivity>(renderer, mappedInput, true));
  }
}

void ActivityManager::goToOpdsServers() {
  auto activity = makeUniqueNoThrow<OpdsServerListActivity>(renderer, mappedInput, true);
  if (!activity) {
    LOG_ERR("ACT", "OOM: OPDS server list activity");
    return;
  }
  replaceActivity(std::move(activity));
}

void ActivityManager::goToPlugins() {
  auto activity = makeUniqueNoThrow<PluginCatalogActivity>(renderer, mappedInput, /*rootMode=*/true);
  if (!activity) {
    LOG_ERR("ACT", "OOM: plugin catalog activity");
    return;
  }
  replaceActivity(std::move(activity));
}

bool ActivityManager::goToReader(std::string path, const bool allowFastInitialRefresh) {
  if (path.empty()) {
    goToFileBrowser("/");
    return true;
  }

  if (currentActivity) {
    // Built in loop() after the current screen is gone; see pendingReaderPath.
    mappedInput.resetHomeButtonInput();
    pendingActivity.reset();
    pendingReaderPath = std::move(path);
    pendingReaderFastRefresh = allowFastInitialRefresh;
    pendingAction = PendingAction::Replace;
    return true;
  }
  auto activity = ReaderActivity::create(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
  if (!activity) {
    LOG_ERR("ACT", "OOM: reader activity");
    return false;
  }
  replaceActivity(std::move(activity));
  return true;
}

bool ActivityManager::goToSleep(bool fromTimeout) {
  auto sleep = std::make_unique<SleepActivity>(renderer, mappedInput, fromTimeout);
  auto* screen = sleep.get();
  replaceActivity(std::move(sleep));
  if (pendingAction == PendingAction::Replace) pendingAction = PendingAction::ReplaceForSleep;
  loop();  // Important: sleep screen must be rendered immediately, the caller will go to sleep right after this returns
  return currentActivity.get() == screen && !screen->drewGray16Image;
}

void ActivityManager::goToBoot() { replaceActivity(std::make_unique<BootActivity>(renderer, mappedInput)); }

void ActivityManager::goToFullScreenMessage(std::string message, EpdFontFamily::Style style) {
  replaceActivity(std::make_unique<FullScreenMessageActivity>(renderer, mappedInput, std::move(message), style));
}

void ActivityManager::goHome(HomeMenuItem initialMenuItem, bool cleanInitialRefresh, bool forceDefaultHome) {
  // Home's first paint is FAST, which cannot clear what a reader leaves behind: dense text and
  // grayscale image planes deposit charge (see GfxRenderer::panelResidue_), and it showed as the
  // previous page ghosting through Home's cover tile. Scrub on the way out of a reader -- and
  // ONLY then. The light list screens (FileBrowser, Settings, ReadingStats) leave nothing to
  // clear, and scrubbing on every return made the most-visited screen the slowest one: 1690ms
  // plus repaints, against 502ms everywhere else.
  const bool leftReaderFrame = currentActivity && currentActivity->isReaderActivity();

#if CROSSPOINT_DESSEN_APPS
  if (!forceDefaultHome && SETTINGS.pluginsEnabled && SETTINGS.customHomeApp[0] != '\0') {
    std::string path = SETTINGS.customHomeApp;
    const size_t fileSlash = path.find_last_of('/');
    if (fileSlash != std::string::npos && fileSlash > 0 &&
        path.compare(fileSlash, std::string::npos, "/app.bin") == 0) {
      const std::string dir = path.substr(0, fileSlash);
      const std::string name = dir.substr(dir.find_last_of('/') + 1);
      if (!name.empty() && name.front() != '.' && PluginLocations::findPluginDir(name.c_str()) == dir &&
          Storage.exists((dir + "/manifest.json").c_str()) && Storage.exists(path.c_str())) {
        if (auto launcher =
                makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, std::move(path), /*homeLauncher=*/true)) {
          // The built-in Home takes this flag itself.
          if (cleanInitialRefresh) renderer.promoteNextRefresh(HalDisplay::HALF_REFRESH);
          replaceActivity(std::move(launcher));
          return;
        }
        LOG_ERR("DSN", "OOM: home launcher");
      }
    }
  }
#endif

  if (initialMenuItem == HomeMenuItem::NONE && currentActivity) initialMenuItem = homeItemFor(currentActivity->kind());
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Settings is drawn in grays there, and a fast refresh keeps their traces.
  if (BoardConfig::isMetalioEInk4Plus() && initialMenuItem == HomeMenuItem::SETTINGS_MENU) cleanInitialRefresh = true;
#endif
  // Leaving a reader cleans on every board (upstream does so on the EEGO A4 alone: its gray page
  // ghosts in Home's dithered areas after a fast refresh).
  replaceActivity(
      std::make_unique<HomeActivity>(renderer, mappedInput, initialMenuItem, cleanInitialRefresh || leftReaderFrame));
}
void ActivityManager::goToCrashReport() { replaceActivity(std::make_unique<CrashActivity>(renderer, mappedInput)); }

void ActivityManager::pushActivity(std::unique_ptr<Activity>&& activity) {
  mappedInput.resetHomeButtonInput();
  pendingReaderPath.clear();
  if (pendingActivity) {
    // Should never happen in practice
    LOG_ERR("ACT", "pendingActivity while pushActivity is not expected");
    pendingActivity.reset();
  }
  pendingActivity = std::move(activity);
  pendingAction = PendingAction::Push;
}

void ActivityManager::popActivity() {
  mappedInput.resetHomeButtonInput();
  pendingReaderPath.clear();
  if (pendingActivity) {
    // Should never happen in practice
    LOG_ERR("ACT", "pendingActivity while popActivity is not expected");
    pendingActivity.reset();
  }
  pendingAction = PendingAction::Pop;
}

bool ActivityManager::preventAutoSleep() const { return currentActivity && currentActivity->preventAutoSleep(); }

bool ActivityManager::requiresExclusiveStorageLoop() const {
  return currentActivity && currentActivity->requiresExclusiveStorageLoop();
}

bool ActivityManager::isReaderActivity() const {
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [](const auto& activity) { return activity->isReaderActivity(); }) ||
         (currentActivity && currentActivity->isReaderActivity());
}

bool ActivityManager::isGoingHome() const {
  return pendingAction == PendingAction::Replace && pendingActivity && isHomeScreen(pendingActivity->kind());
}

ReaderActivity* ActivityManager::foregroundReader() const {
  return pendingAction == PendingAction::None && currentActivity ? currentActivity->asReaderActivity() : nullptr;
}

bool ActivityManager::isRemoteReaderContext() const {
  return pendingAction == PendingAction::None && currentActivity && currentActivity->acceptsRemoteInput();
}

bool ActivityManager::remoteClick(const RemoteButton button) {
  if (!isRemoteReaderContext()) return false;
  if (RenderLock::peek() || requestedUpdate.load()) {
    // Kept for when the drawing ends, like a page turn: the latest click wins.
    queuedRemoteClick = button;
    noteQueuedRemoteInput();
    return true;
  }
  return mappedInput.injectRemoteClick(button);
}

bool ActivityManager::isForegroundHomeShown() const {
  return pendingAction == PendingAction::None && currentActivity && currentActivity->kind() == ScreenKind::Home &&
         paintedVisit.load(std::memory_order_acquire) == screenVisit;
}

bool ActivityManager::isOnlyHomeOrReader() const {
  return pendingAction == PendingAction::None && stackActivities.empty() && currentActivity &&
         (isHomeScreen(currentActivity->kind()) || currentActivity->isReaderActivity());
}

namespace {
constexpr int MAX_QUEUED_REMOTE_TURNS = 3;
constexpr unsigned long QUEUED_REMOTE_TURN_MAX_AGE_MS = 4000;
}  // namespace

bool ActivityManager::remoteShortcut(const RemoteShortcut shortcut) {
  auto* reader = foregroundReader();
  if (!reader || !reader->supportsRemoteShortcuts()) return false;
  const bool shown = reader->pageRendered.load(std::memory_order_acquire);
  // Read before the render lock: the render clears it with the lock held.
  const bool betweenChapters = reader->chapterChanging.load(std::memory_order_acquire);
  const bool turnsWaiting = queuedRemoteTurnVisit == screenVisit && queuedRemoteTurns != 0;
  const bool inOrder = shortcut == RemoteShortcut::Bookmark && (turnsWaiting || remoteBookmarkWaiting());
  if (inOrder || !remoteTurnAccepted(shown, RenderLock::peek(), betweenChapters, reader->inputOverPage())) {
    if (!shown || reader->inputOverPage()) return false;
    noteQueuedRemoteInput();
    if (shortcut == RemoteShortcut::Bookmark) {
      const int before = queuedRemoteShortcut == shortcut ? queuedTurnsBeforeBookmark : 0;
      queuedTurnsBeforeBookmark = static_cast<int8_t>(
          std::clamp(before + queuedRemoteTurns, -MAX_QUEUED_REMOTE_TURNS, MAX_QUEUED_REMOTE_TURNS));
      queuedRemoteTurns = 0;
    }
    queuedRemoteShortcut = shortcut;
    return true;
  }
  return reader->remoteShortcut(shortcut);
}

bool ActivityManager::remoteSync() {
  auto* reader = foregroundReader();
  if (!reader || !reader->pageRendered.load(std::memory_order_acquire) || reader->inputOverPage()) return false;
  reader->stopAutoPageTurn();
  noteQueuedRemoteInput();
  queuedRemoteSync = true;
  return true;
}

bool ActivityManager::remoteTurn(const bool forward, const bool chapter) {
  if (!isRemoteReaderContext() || mappedInput.hasRemoteClick()) return false;
  auto* reader = foregroundReader();
  if (!reader || reader->inputOverPage()) {
    return !chapter && remoteClick(forward ? RemoteButton::Next : RemoteButton::Previous);
  }
  const bool shown = reader->pageRendered.load(std::memory_order_acquire);
  // Read before the render lock, as in remoteShortcut(). Another chapter skip needs no page.
  const bool betweenChapters = !chapter && reader->chapterChanging.load(std::memory_order_acquire);
  if (remoteBookmarkWaiting() ||
      !remoteTurnAccepted(shown, RenderLock::peek(), betweenChapters, reader->inputOverPage())) {
    // A press during a page draw or a background slice is kept, not lost: a remote has no held
    // state to read back later, so a dropped press is simply gone.
    if (!shown || chapter) return false;
    if (queuedRemoteTurnVisit != screenVisit) queuedRemoteTurns = 0;
    queuedRemoteTurns = static_cast<int8_t>(
        std::clamp(queuedRemoteTurns + (forward ? 1 : -1), -MAX_QUEUED_REMOTE_TURNS, MAX_QUEUED_REMOTE_TURNS));
    noteQueuedRemoteInput();
    return true;
  }
  const bool turned = chapter ? reader->skipPages(forward ? 1 : -1) : reader->pageTurn(forward);
  if (turned) {
    if (chapter) queuedRemoteTurns = 0;  // meant for the chapter just left
    reader->noteRemoteTurn(forward, chapter);
    requestUpdate();
  }
  return turned;
}

void ActivityManager::noteQueuedRemoteInput() {
  if (queuedRemoteTurnVisit != screenVisit) {
    queuedRemoteTurns = 0;
    queuedRemoteClick = RemoteButton::None;
    queuedRemoteShortcut = RemoteShortcut::None;
    queuedRemoteSync = false;
  }
  queuedRemoteTurnVisit = screenVisit;
  queuedRemoteTurnAtMs = millis();
  if (auto* reader = foregroundReader()) reader->interruptBackgroundWork();
}

bool ActivityManager::applyQueuedRemoteInput() {
  if (radioStoppedForSync && !queuedRemoteSync && pendingAction == PendingAction::None) {
    // The sync was dropped or could not start, and the book is still in front: the remote comes back.
    // A new screen visit starts the radio by itself.
    const bool sameVisit = queuedRemoteTurnVisit == screenVisit;
    if (sameVisit && !bleturner::beforeScreenChange(0, false)) return false;
    radioStoppedForSync = false;
    if (sameVisit) bleturner::requestConnect();
  }
  if (queuedRemoteTurns == 0 && queuedRemoteClick == RemoteButton::None &&
      queuedRemoteShortcut == RemoteShortcut::None && !queuedRemoteSync)
    return false;
  // Another screen, or a wait so long the reader would no longer expect it. A sync already stopping the
  // radio goes on: a remote that fell silent can hold its link for several seconds.
  if (queuedRemoteTurnVisit != screenVisit ||
      (!radioStoppedForSync && millis() - queuedRemoteTurnAtMs > QUEUED_REMOTE_TURN_MAX_AGE_MS)) {
    queuedRemoteTurns = 0;
    queuedRemoteClick = RemoteButton::None;
    queuedRemoteShortcut = RemoteShortcut::None;
    queuedRemoteSync = false;
    return false;
  }
  if (!isRemoteReaderContext()) return false;
  if (auto* book = foregroundReader(); book && book->chapterChanging.load(std::memory_order_acquire)) return false;
  if (RenderLock::peek() || requestedUpdate.load()) return false;
  if (queuedRemoteClick != RemoteButton::None) {
    // Refused while a device key is in this frame; tried again next loop.
    if (!mappedInput.injectRemoteClick(queuedRemoteClick)) return false;
    queuedRemoteClick = RemoteButton::None;
    return true;
  }
  auto* reader = foregroundReader();
  if (!reader || reader->inputOverPage()) {
    queuedRemoteTurns = 0;
    queuedRemoteShortcut = RemoteShortcut::None;
    queuedRemoteSync = false;
    return false;
  }
  const bool bookmark = queuedRemoteShortcut == RemoteShortcut::Bookmark;
  if (bookmark && queuedTurnsBeforeBookmark == 0) {
    // Refused while the chapter a replayed turn led to is still loading; tried again next loop.
    if (!reader->remoteShortcut(RemoteShortcut::Bookmark)) return false;
    queuedRemoteShortcut = RemoteShortcut::None;
    return true;
  }
  if (!bookmark && queuedRemoteShortcut != RemoteShortcut::None) {
    const RemoteShortcut shortcut = queuedRemoteShortcut;
    queuedRemoteShortcut = RemoteShortcut::None;
    queuedRemoteTurns = 0;  // the shortcut opens something over the page
    return reader->remoteShortcut(shortcut);
  }
  if (!bookmark && queuedRemoteTurns == 0) {
    // The sync maps the position and opens TLS: the radio's heap first. Its stop can take several loops.
    radioStoppedForSync = true;
    if (!bleturner::beforeScreenChange(0, false)) return false;
    queuedRemoteSync = false;
    return reader->startProgressSync();
  }
  int8_t& turns = bookmark ? queuedTurnsBeforeBookmark : queuedRemoteTurns;
  const bool forward = turns > 0;
  turns = static_cast<int8_t>(turns + (forward ? -1 : 1));
  queuedRemoteTurnAtMs = millis();
  const bool turned = reader->pageTurn(forward);
  if (turned) {
    reader->noteRemoteTurn(forward, false);
    requestUpdate();
  }
  return turned;
}

bool ActivityManager::handleForcedRefresh() { return currentActivity && currentActivity->handleForcedRefresh(); }

void ActivityManager::syncGlyphSlab() {
  if (!currentActivity) return;
  // Before a draw, under the render lock (re-entrant, so callers holding it are fine): suspending
  // the slab frees it.
  RenderLock lock;
  if (auto* fcm = renderer.getFontCacheManager()) {
    if (auto* fd = fcm->getDecompressor(); fd && fd->slabEnabled() != currentActivity->wantsGlyphSlab()) {
      fd->setSlabEnabled(!fd->slabEnabled());
    }
  }
}

bool ActivityManager::startShortcutSync() {
  return pendingAction == PendingAction::None && currentActivity && currentActivity->startShortcutSync();
}

bool ActivityManager::closePanelsOverPage() {
  if (pendingAction != PendingAction::None) return true;
  return currentActivity && currentActivity->closeOverPage();
}

bool ActivityManager::skipLoopDelay() const { return currentActivity && currentActivity->skipLoopDelay(); }

ScreenshotInfo ActivityManager::getScreenshotInfo() const {
  if (currentActivity) {
    return currentActivity->getScreenshotInfo();
  }
  return {};
}

void ActivityManager::prepareForSleep() {
  RenderLock lock;
  for (const auto& activity : stackActivities) activity->prepareForSleep();
  if (currentActivity) currentActivity->prepareForSleep();
}

void ActivityManager::requestUpdate(bool immediate) {
  updateRequests.fetch_add(1, std::memory_order_relaxed);
  if (immediate) {
    if (renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
  } else {
    // Deferring the update until current loop is finished
    // This is to avoid multiple updates being requested in the same loop
    requestedUpdate = true;
  }
}
void ActivityManager::requestUpdateAndWait() {
  if (!renderTaskHandle) {
    return;
  }
  updateRequests.fetch_add(1, std::memory_order_relaxed);

  // Atomic section to perform checks
  taskENTER_CRITICAL(&activityManagerSpinlock);
  auto currTaskHandler = xTaskGetCurrentTaskHandle();
  bool isRenderTask = (currTaskHandler == renderTaskHandle);
  bool alreadyWaiting = (waitingTaskHandle != nullptr);
  bool holdingRenderLock = RenderLock::heldByCurrentTask();
  if (!alreadyWaiting && !isRenderTask && !holdingRenderLock) {
    waitingTaskHandle = currTaskHandler;
  }
  taskEXIT_CRITICAL(&activityManagerSpinlock);

  // Render task cannot call requestUpdateAndWait() or it will cause a deadlock
  assert(!isRenderTask && "Render task cannot call requestUpdateAndWait()");

  // There should never be the case where 2 tasks are waiting for a render at the same time
  assert(!alreadyWaiting && "Already waiting for a render to complete");

  // Cannot call while holding RenderLock or it will cause a deadlock
  assert(!holdingRenderLock && "Cannot call requestUpdateAndWait() while holding RenderLock");

  xTaskNotify(renderTaskHandle, 1, eIncrement);
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}
