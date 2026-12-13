#include "CatalogActivity.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <FreeInkUIIcon.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/CatalogScreens.h"
#include "components/HomeTabBar.h"
#include "components/icons/search32.h"

void CatalogActivity::onEnter() {
  UiListActivity::onEnter();
  app.on(ACTION_SEARCH, &CatalogActivity::onSearchEvent, this);
  app.on(ACTION_CANCEL, &CatalogActivity::onCancelEvent, this);
}

void CatalogActivity::onExit() {
  resumeGlyphSlab();
  Activity::onExit();
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    restartAfterWifi();
  }
}

void CatalogActivity::restartAfterWifi() { silentRestart(); }

bool CatalogActivity::wifiConnected() {
  return WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0);
}

void CatalogActivity::fail(const StrId message, const std::string& detail) {
  resumeGlyphSlab();
  state = State::ERROR;
  // One assignment: a render may read errorMessage once the state is ERROR.
  errorMessage = detail.empty() ? std::string(I18N.get(message)) : std::string(I18N.get(message)) + " (" + detail + ")";
  requestUpdate();
}

void CatalogActivity::beginLoading() {
  state = State::LOADING;
  statusMessage = tr(STR_LOADING);
  requestUpdate(true);
}

void CatalogActivity::checkAndConnectWifi() {
  if (wifiConnected())
    startBrowseOnline();
  else
    launchWifiSelection();
}

void CatalogActivity::startBrowseOnline() {
  // The TLS handshake needs a ~20KB block. SD fonts the screens underneath left resident (a
  // Japanese title on Home loads tens of KB) can leave too little, and wolfSSL then fails with
  // MEMORY_E before any request is sent. Fonts reload when something draws with them again.
  {
    RenderLock lock;
    sdFontSystem.releaseAllResidentFonts(renderer);
  }
  LOG_DBG("CAT", "Heap before first fetch: %u free, %u max block", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  startBrowse();
}

void CatalogActivity::launchWifiSelection() {
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    LOG_ERR("CAT", "OOM: Wi-Fi selection");
    fail(StrId::STR_MEMORY_ERROR);
    return;
  }
  state = State::WIFI_SELECTION;
  requestUpdate();
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled)
      wifiSelectionCancelled();
    else
      startBrowseOnline();
  });
}

void CatalogActivity::wifiSelectionCancelled() { fail(StrId::STR_WIFI_CONN_FAILED); }

void CatalogActivity::launchSearch() {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_SEARCH), searchPrefill());
  if (!keyboard) {
    LOG_ERR("CAT", "OOM: search keyboard");
    fail(StrId::STR_MEMORY_ERROR);
    return;
  }
  state = State::SEARCH_INPUT;
  requestUpdate();
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    state = State::BROWSING;
    if (!result.isCancelled)
      performSearch(std::get<KeyboardResult>(result.data).text);
    else
      requestUpdate();
  });
}

void CatalogActivity::onSearchEvent(const freeink::ui::ActionEvent&, void* user) {
  auto* self = static_cast<CatalogActivity*>(user);
  if (self->state != State::BROWSING || !self->hasSearch()) return;
  self->app.clearTapFlash();
  self->launchSearch();
}

void CatalogActivity::onCancelEvent(const freeink::ui::ActionEvent&, void* user) {
  auto* self = static_cast<CatalogActivity*>(user);
  if (self->state != State::DOWNLOADING) return;
  self->app.clearTapFlash();
  self->cancelDownload = true;
}

bool CatalogActivity::handleCustomInput() {
  if (state == State::WIFI_SELECTION || state == State::SEARCH_INPUT || state == State::DOWNLOADING) return true;
  // A catalog shown as a tab (a band above it, the bar below) keeps both usable in every settled
  // state: without this an error screen left them drawn but dead, and a tap on either retried.
  const bool tabbed = hasTabBar() || ringTopTabCount() > 0;
  if (state == State::ERROR) {
    // Back first: a header back tap is also a screen tap, which means Retry here.
    int x = 0, y = 0;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      onBackButton();
    } else if (tabbed && (handleTabBarInput() || routeListTouch())) {
      // The bar, or a pill of the band, took it.
    } else if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
      if (wifiConnected())
        retryBrowse();
      else
        launchWifiSelection();
    } else if (tabbed) {
      navigateButtons();  // Up/Down still walk the band and the bar
    }
    return true;
  }
  if (state == State::CHECK_WIFI || state == State::LOADING) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      onBackButton();
    } else if (tabbed && !(handleTabBarInput() || routeListTouch())) {
      navigateButtons();
    }
    return true;
  }
  // Previous on a searchable list's top row opens search on release. Lists
  // move on press, so latch that press instead of stepping; holding still
  // pages (navigateButtons() drops the latch when the selection moves).
  // On a tabbed catalog Up belongs to the ring (it leaves the top row for the band), so only Left
  // opens search there, and only while the cursor is on the rows.
  const auto searchKey = tabbed ? MappedInputManager::Button::ScreenLeft : MappedInputManager::Button::NavPrevious;
  if (mappedInput.wasPressed(searchKey)) {
    searchPending =
        state == State::BROWSING && hasSearch() && nav.selected == 0 && ringFocus() == TabRing::Focus::Content;
    return searchPending;
  }
  if (searchPending && mappedInput.wasReleased(searchKey)) {
    searchPending = false;
    launchSearch();
    return true;
  }
  return false;
}

void CatalogActivity::navigateButtons() {
  const int before = nav.selected;
  UiListActivity::navigateButtons();
  if (nav.selected != before) searchPending = false;
}

void CatalogActivity::beginDownload(const std::string& title) {
  // A TLS record needs a ~17KB contiguous block. Drawing a CJK title on the progress screen
  // would allocate the 24KB glyph slab mid-transfer and take it, so the slab stays off until
  // the download ends.
  {
    RenderLock lock;
    if (const auto* fcm = renderer.getFontCacheManager()) {
      if (auto* fd = fcm->getDecompressor()) {
        fd->setSlabEnabled(false);
        slabSuspended = true;
      }
    }
  }
  state = State::DOWNLOADING;
  statusMessage = title;
  downloadProgress = downloadTotal = 0;
  cancelDownload = goHomeAfterCancel = false;
  requestUpdate(true);
}

void CatalogActivity::onDownloadProgress(const size_t downloaded, const size_t total) {
  downloadProgress = downloaded;
  downloadTotal = total;
  // Home cancels immediately; other configured actions are deferred to the
  // next main-loop pass by the transfer input pump.
  mappedInput.update(true);
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) cancelDownload = true;
  if (mappedInput.wasHomeGesture()) cancelDownload = goHomeAfterCancel = true;
  routeTouch(mappedInput);
  const int percent = total > 0 ? static_cast<int>(static_cast<uint64_t>(downloaded) * 100 / total) : 0;
  const unsigned long now = millis();
  if (percent >= 100 || lastRenderedPercent < 0 || percent >= lastRenderedPercent + 5 ||
      now - lastProgressUpdateMs >= 5000) {
    lastRenderedPercent = percent;
    lastProgressUpdateMs = now;
    requestUpdate(true);
  }
}

HttpDownloader::DownloadError CatalogActivity::downloadFile(const std::string& url, const std::string& dest,
                                                            const std::string& user, const std::string& password,
                                                            const std::vector<HttpDownloader::Header>& headers,
                                                            const std::string* postBody, const char* postContentType) {
  downloadProgress = downloadTotal = 0;
  lastDownloadStatus = 0;
  lastRenderedPercent = -1;
  lastProgressUpdateMs = 0;
  lowHeapRefused = false;
  // Rebuildable SD-font caches can hold tens of KB the TLS session needs for
  // a multi-MB file; release them up front (they repopulate on demand) and
  // refuse to start below the floor. A doomed transfer otherwise dies
  // mid-stream with MEMORY_E, or abort()s on an interior allocation.
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("CAT", "Low heap for download (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    lowHeapRefused = true;
    return HttpDownloader::HTTP_ERROR;
  }
  if (postBody) {
    return HttpDownloader::postToFile(
        url, *postBody, postContentType ? postContentType : "application/octet-stream", dest,
        [this](size_t downloaded, size_t total) { onDownloadProgress(downloaded, total); }, &cancelDownload);
  }
  const auto result = HttpDownloader::downloadToFile(
      url, dest, [this](size_t downloaded, size_t total) { onDownloadProgress(downloaded, total); }, &cancelDownload,
      user, password, headers);
  // lastStatus() is only fresh when this request reached the server.
  if (result == HttpDownloader::HTTP_ERROR || result == HttpDownloader::UNAUTHORIZED) {
    lastDownloadStatus = HttpDownloader::lastStatus();
  }
  return result;
}

void CatalogActivity::resumeGlyphSlab() {
  if (!slabSuspended) return;
  RenderLock lock;
  if (const auto* fcm = renderer.getFontCacheManager()) {
    if (auto* fd = fcm->getDecompressor()) fd->setSlabEnabled(true);
  }
  slabSuspended = false;
}

void CatalogActivity::finishDownload(const HttpDownloader::DownloadError result, const std::string& detail) {
  resumeGlyphSlab();
  if (result == HttpDownloader::ABORTED && goHomeAfterCancel) {
    onGoHome();
  } else if (result == HttpDownloader::OK || result == HttpDownloader::ABORTED) {
    downloadFinished(result == HttpDownloader::ABORTED);
  } else if (lowHeapRefused) {
    lowHeapRefused = false;
    fail(StrId::STR_LOW_MEMORY_RETRY);
  } else {
    LOG_ERR("CAT", "Download failed: %d %s", static_cast<int>(result), detail.c_str());
    fail(StrId::STR_DOWNLOAD_FAILED, detail);
  }
}

void CatalogActivity::render(RenderLock&& lock) {
  // The window matches catalogContentMargin() only without a tab band or tab bar.
  const bool plainLayout = ringTopTabCount() == 0 && !hasTabBar();
  const auto visit = state == State::DOWNLOADING && plainLayout ? activityManager.visit() : 0;
  if (!visit || downloadVisit != visit) {
    downloadVisit = 0;
    UiListActivity::render(std::move(lock));
    downloadVisit = visit;
    return;
  }

  // The cancel button moves when a transfer switches from byte count to bar.
  const auto margin = catalogContentMargin();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight() - margin.top - margin.bottom;
  renderer.fillRect(0, margin.top, width, height, false);
  renderUi();
  renderer.displayWindow(0, margin.top, width, height);
}

void CatalogActivity::screenHeader(UiScreen& screen, const char* title) {
  if (downloadVisit) {
    screen.setContentMarginFromScreen(catalogContentMargin());
    return;
  }
  const bool search = state == State::BROWSING && hasSearch();
  const bool band = ringTopTabCount() > 0;
  catalogScreenHeader(
      screen, renderer, title, search ? freeink::ui::bitmapFromIcon(icon_search_32) : freeink::ui::BitmapRef{},
      search ? ACTION_SEARCH : freeink::ui::NO_ACTION, band, hasTabBar() ? HomeTabBar::bottomInset() : -1);
  if (band) buildTopBand(screen);
}

bool CatalogActivity::buildStatusScreen(UiScreen& screen, const bool boldError, const bool showDownloadTotal) {
  switch (state) {
    case State::DOWNLOADING:
      catalogDownloadScreen(screen, statusMessage.c_str(), downloadProgress, showDownloadTotal ? downloadTotal : 0,
                            ACTION_CANCEL);
      break;
    case State::ERROR:
      if (mappedInput.hasTouch()) {
        catalogCenteredBlock(screen, {{tr(STR_ERROR_MSG), boldError}, {errorMessage.c_str()}, {tr(STR_TAP_TO_RETRY)}});
      } else {
        catalogCenteredBlock(screen, {{tr(STR_ERROR_MSG), boldError}, {errorMessage.c_str()}});
      }
      break;
    case State::CHECK_WIFI:
    case State::WIFI_SELECTION:
    case State::SEARCH_INPUT:
    case State::LOADING:
      screen.centeredText(statusMessage.c_str(), screen.theme().bodyText);
      break;
    default:
      return false;
  }
  return true;
}
