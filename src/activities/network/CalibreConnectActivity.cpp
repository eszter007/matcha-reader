#include "CalibreConnectActivity.h"

#include <BlockCache.h>
#include <DictIndex.h>
#include <ESPmDNS.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Memory.h>
#include <WiFi.h>

#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "WifiStart.h"
#include "components/HomeTabBar.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TaskWatchdog.h"

namespace {
constexpr const char* HOSTNAME = "matcha";
}  // namespace

void CalibreConnectActivity::onEnter() {
  Activity::onEnter();

  requestUpdate();
  state = CalibreConnectState::WIFI_SELECTION;
  connectedIP.clear();
  connectedSSID.clear();
  lastHandleClientTime = 0;
  lastProgressReceived = 0;
  lastProgressTotal = 0;
  currentUploadName.clear();
  lastCompleteName.clear();
  lastCompleteAt = 0;
  lastProcessedCompleteAt = 0;
  exitRequested = false;
  failedDetail = nullptr;

  if (WiFi.status() != WL_CONNECTED) {
    auto wifiScreen = wifistart::makeScreen(renderer, mappedInput, "CAL");
    if (!wifiScreen) {
      failedDetail = tr(STR_LOW_MEMORY_RETRY);
      state = CalibreConnectState::ERROR;
      requestUpdate();
      return;
    }
    startActivityForResult(std::move(wifiScreen), [this](const ActivityResult& result) {
      if (!result.isCancelled) {
        const auto& wifi = std::get<WifiResult>(result.data);
        connectedIP = wifi.ip;
        connectedSSID = wifi.ssid;
      }
      onWifiSelectionComplete(!result.isCancelled);
    });
  } else {
    connectedIP = WiFi.localIP().toString().c_str();
    connectedSSID = WiFi.SSID().c_str();
    startWebServer();
  }
}

void CalibreConnectActivity::onExit() {
  Activity::onExit();

  MDNS.end();
  // Close the sockets while the network stack is still up: touch boards turn
  // WiFi off below without rebooting, and the destructor runs after that.
  webServer.reset();

  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    // Button boards reboot here, which drops the replacement screen; reboot into the chosen tab.
    if (exitTab != HomeTab::Count) {
      silentRestartToHomeTab(static_cast<int>(exitTab));
    } else {
      silentRestart();
    }
  }
  wifistart::reloadFonts(renderer);
}

void CalibreConnectActivity::onWifiSelectionComplete(const bool connected) {
  if (!connected) {
    finish();
    return;
  }

  startWebServer();
}

void CalibreConnectActivity::startWebServer() {
  state = CalibreConnectState::SERVER_STARTING;
  requestUpdate();

  MDNS.end();
  if (MDNS.begin(HOSTNAME)) {
    // mDNS is optional for the Calibre plugin but still helpful for users.
    LOG_DBG("CAL", "mDNS started: http://%s.local/", HOSTNAME);
  }

  // Heap-critical allocation: SD-font caches retained for the CJK UI fallback
  // are rebuildable — release them (again: the WiFi selection screen may have
  // repopulated them rendering a CJK SSID) so the server object doesn't abort
  // on OOM. See CrossPointWebServerActivity::startWebServer().
  LOG_DBG("CAL", "Free heap before font release: %d bytes", ESP.getFreeHeap());
  // The fonts too, not just the glyph caches: this screen renders no book text, and
  // the resident SD families are the larger half -- a broad CJK face holds a multi-KB interval
  // table plus its kern tables for the whole session. The web server starts with barely 30 KB
  // free, and lwIP takes its send buffers from that same heap; the shortfall is what turns a
  // large asset into a stalled socket. onExit() loads the fonts again.
  wifistart::releaseFonts(renderer);
  // Same reasoning as CrossPointWebServerActivity::startWebServer(): this screen reads no
  // dictionary, and its resident caches are several KB on a heap that is about to hand lwIP its
  // send buffers. Outside the render lock -- it touches no pixels.
  DictIndex::releaseCaches();
  BlockCache::clear();  // dictionary files may be replaced while this screen is open
  LOG_DBG("CAL", "Free heap before server alloc: %d bytes", ESP.getFreeHeap());

  webServer = makeUniqueNoThrow<CrossPointWebServer>();
  if (!webServer) {
    failedDetail = tr(STR_LOW_MEMORY_RETRY);
    LOG_ERR("CAL", "Not enough memory to start Calibre server");
    state = CalibreConnectState::ERROR;
    requestUpdate();
    return;
  }
  webServer->begin(renderer);

  if (webServer->isRunning()) {
    state = CalibreConnectState::SERVER_RUNNING;
    requestUpdate();
  } else {
    state = CalibreConnectState::ERROR;
    requestUpdate();
  }
}

bool CalibreConnectActivity::routeTabBar() {
  // Below the File Transfer menu: the Transfer tab leads back to it, as from the server screen.
  const auto result = HomeTabBar::routeBelowRoot(mappedInput, renderer, HomeTab::Transfer, tabFocus, exitTab);
  if (result == HomeTabBar::Input::None) return false;
  // A cursor move or a touch that hides the cursor redraws the bar: full repaint, since a
  // status-only repaint does not reach it.
  if (result != HomeTabBar::Input::Consumed || tabFocus >= 0) {
    if (result == HomeTabBar::Input::Consumed) tabFocus = -1;
    serverScreenVisit = 0;
    requestUpdate();
  }
  return true;
}

void CalibreConnectActivity::loop() {
  if (routeTabBar()) return;
  // On release, or the menu underneath gets the release and closes too.
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    exitRequested = true;
  }

  if (webServer && webServer->isRunning()) {
    const unsigned long timeSinceLastHandleClient = millis() - lastHandleClientTime;
    if (lastHandleClientTime > 0 && timeSinceLastHandleClient > 100) {
      LOG_DBG("CAL", "WARNING: %lu ms gap since last handleClient", timeSinceLastHandleClient);
    }

    resetTaskWatchdogIfSubscribed();
    constexpr int MAX_ITERATIONS = 80;
    for (int i = 0; i < MAX_ITERATIONS && webServer->isRunning(); i++) {
      webServer->handleClient();
      if ((i & 0x07) == 0x07) {
        resetTaskWatchdogIfSubscribed();
      }
      if ((i & 0x0F) == 0x0F) {
        yield();
        if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
          exitRequested = true;
          break;
        }
      }
    }
    lastHandleClientTime = millis();

    const auto status = webServer->getWsUploadStatus();
    bool changed = false;
    if (status.inProgress) {
      if (status.received != lastProgressReceived || status.total != lastProgressTotal ||
          status.filename != currentUploadName) {
        lastProgressReceived = status.received;
        lastProgressTotal = status.total;
        currentUploadName = status.filename;
        changed = true;
      }
    } else if (lastProgressReceived != 0 || lastProgressTotal != 0) {
      lastProgressReceived = 0;
      lastProgressTotal = 0;
      currentUploadName.clear();
      changed = true;
    }
    // Only update lastCompleteAt if the server has a NEW value (not one we already processed)
    // This prevents restoring an old value after the 6s timeout clears it
    if (status.lastCompleteAt != 0 && status.lastCompleteAt != lastProcessedCompleteAt) {
      lastCompleteAt = status.lastCompleteAt;
      lastCompleteName = status.lastCompleteName;
      lastProcessedCompleteAt = status.lastCompleteAt;  // Mark this value as processed
      changed = true;
    }
    if (lastCompleteAt > 0 && (millis() - lastCompleteAt) >= 6000) {
      lastCompleteAt = 0;
      lastCompleteName.clear();
      // Note: we DON'T reset lastProcessedCompleteAt here, so we won't re-process the old server value
      changed = true;
    }
    // Upload progress changes on every chunk, and each fast repaint drives the
    // screen's black pixels again; repaint at most every kMinRepaintMs.
    constexpr unsigned long kMinRepaintMs = 5000;
    if (changed) repaintPending = true;
    if (repaintPending && millis() - lastRepaintAt >= kMinRepaintMs) {
      repaintPending = false;
      lastRepaintAt = millis();
      requestUpdate();
    }
  }

  if (exitRequested) {
    finish();
    return;
  }
}

void CalibreConnectActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  // The status area ends above the bottom bar, so status repaints leave the bar alone.
  const int contentBottom = HomeTabBar::enabled() ? HomeTabBar::top(renderer) : pageHeight;

  const bool statusOnly = state == CalibreConnectState::SERVER_RUNNING && serverScreenVisit == activityManager.visit();
  if (!statusOnly) {
    renderer.clearScreen();
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_CALIBRE_WIRELESS),
                   nullptr, HomeTabBar::showsBackButton(true));
  }
  const auto height = renderer.getLineHeight(UI_10_FONT_ID);
  const auto top = (pageHeight - height) / 2;

  if (state == CalibreConnectState::SERVER_STARTING) {
    renderer.drawCenteredText(UI_12_FONT_ID, top, tr(STR_CALIBRE_STARTING));
  } else if (state == CalibreConnectState::ERROR) {
    renderer.drawCenteredText(UI_12_FONT_ID, top, tr(STR_CONNECTION_FAILED), true, EpdFontFamily::BOLD);
    if (failedDetail) {
      renderer.drawCenteredText(UI_10_FONT_ID, top + renderer.getLineHeight(UI_12_FONT_ID) + metrics.verticalSpacing,
                                failedDetail);
    }
  } else if (state == CalibreConnectState::SERVER_RUNNING) {
    const int headingHeight = renderer.getTextHeight(UI_12_FONT_ID) + metrics.verticalSpacing * 2;
    const int setupY = metrics.topPadding + metrics.headerHeight + metrics.tabBarHeight + metrics.verticalSpacing * 4;
    const int instructionsY = setupY + headingHeight;
    const int statusY = instructionsY + height * 3 + metrics.verticalSpacing * 4;
    const int statusTop = statusY + headingHeight;
    int y = statusTop;
    if (statusOnly) {
      renderer.fillRect(0, statusTop, pageWidth, contentBottom - statusTop, false);
    } else {
      GUI.drawSubHeader(renderer, Rect{0, metrics.topPadding + metrics.headerHeight, pageWidth, metrics.tabBarHeight},
                        connectedSSID.c_str(), (std::string(tr(STR_IP_ADDRESS_PREFIX)) + connectedIP).c_str());

      renderer.drawText(UI_12_FONT_ID, metrics.contentSidePadding, setupY, tr(STR_CALIBRE_SETUP), true,
                        EpdFontFamily::BOLD);

      renderer.drawText(SMALL_FONT_ID, metrics.contentSidePadding, instructionsY, tr(STR_CALIBRE_INSTRUCTION_1));
      renderer.drawText(SMALL_FONT_ID, metrics.contentSidePadding, instructionsY + height,
                        tr(STR_CALIBRE_INSTRUCTION_2));
      renderer.drawText(SMALL_FONT_ID, metrics.contentSidePadding, instructionsY + height * 2,
                        tr(STR_CALIBRE_INSTRUCTION_3));
      renderer.drawText(SMALL_FONT_ID, metrics.contentSidePadding, instructionsY + height * 3,
                        tr(STR_CALIBRE_INSTRUCTION_4));

      renderer.drawText(UI_12_FONT_ID, metrics.contentSidePadding, statusY, tr(STR_CALIBRE_STATUS), true,
                        EpdFontFamily::BOLD);
    }

    if (lastProgressTotal > 0 && lastProgressReceived <= lastProgressTotal) {
      std::string label = tr(STR_CALIBRE_RECEIVING);
      if (!currentUploadName.empty()) {
        label += ": " + currentUploadName;
        label = renderer.truncatedText(SMALL_FONT_ID, label.c_str(), pageWidth - metrics.contentSidePadding * 2,
                                       EpdFontFamily::REGULAR);
      }
      renderer.drawText(SMALL_FONT_ID, metrics.contentSidePadding, y, label.c_str());
      GUI.drawProgressBar(renderer,
                          Rect{metrics.contentSidePadding, y + height + metrics.verticalSpacing,
                               pageWidth - metrics.contentSidePadding * 2, metrics.progressBarHeight},
                          lastProgressReceived, lastProgressTotal);
      y += height + metrics.verticalSpacing * 2 + metrics.progressBarHeight;
    }

    if (lastCompleteAt > 0 && (millis() - lastCompleteAt) < 6000) {
      std::string msg = std::string(tr(STR_CALIBRE_RECEIVED)) + lastCompleteName;
      msg = renderer.truncatedText(SMALL_FONT_ID, msg.c_str(), pageWidth - metrics.contentSidePadding * 2,
                                   EpdFontFamily::REGULAR);
      renderer.drawText(SMALL_FONT_ID, metrics.contentSidePadding, y, msg.c_str());
    }

    if (!HomeTabBar::enabled()) {
      const auto labels = mappedInput.mapLabels(tr(STR_EXIT), "", "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
    if (statusOnly) {
      renderer.displayWindow(0, statusTop, pageWidth, contentBottom - statusTop);
      return;
    }
  }
  if (HomeTabBar::enabled()) {
    HomeTabBar::draw(renderer, HomeTab::Transfer, tabFocus);
  }
  serverScreenVisit = state == CalibreConnectState::SERVER_RUNNING ? activityManager.visit() : 0;
  renderer.displayBuffer();
}
