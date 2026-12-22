#pragma once

#include <functional>
#include <memory>
#include <string>

#include "activities/Activity.h"
#include "components/HomeTabBar.h"
#include "network/CrossPointWebServer.h"

enum class CalibreConnectState { WIFI_SELECTION, SERVER_STARTING, SERVER_RUNNING, ERROR };

/**
 * CalibreConnectActivity starts the file transfer server in STA mode,
 * but renders Calibre-specific instructions instead of the web transfer UI.
 */
class CalibreConnectActivity final : public Activity {
  CalibreConnectState state = CalibreConnectState::WIFI_SELECTION;

  std::unique_ptr<CrossPointWebServer> webServer;
  std::string connectedIP;
  std::string connectedSSID;
  unsigned long lastHandleClientTime = 0;
  size_t lastProgressReceived = 0;
  size_t lastProgressTotal = 0;
  std::string currentUploadName;
  std::string lastCompleteName;
  unsigned long lastCompleteAt = 0;
  unsigned long lastProcessedCompleteAt = 0;  // Track which server value we've already processed
  unsigned long lastRepaintAt = 0;
  bool repaintPending = false;
  uint32_t serverScreenVisit = 0;
  bool exitRequested = false;
  // Bottom-bar cursor slot on button boards; -1 when the cursor is elsewhere.
  int tabFocus = -1;
  // Tab chosen in the bottom bar; HomeTab::Count when none was.
  HomeTab exitTab = HomeTab::Count;
  // Why the connection failed, shown under the heading; nullptr when unknown.
  const char* failedDetail = nullptr;

  void renderServerRunning() const;

  void onWifiSelectionComplete(bool connected);
  void startWebServer();
  bool routeTabBar();

 public:
  explicit CalibreConnectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("CalibreConnect", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool skipLoopDelay() override { return webServer && webServer->isRunning(); }
  bool preventAutoSleep() override { return webServer && webServer->isRunning(); }
};
