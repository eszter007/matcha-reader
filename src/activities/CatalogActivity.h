#pragma once

#include <I18n.h>

#include "SuccessAutoClose.h"
#include "UiListActivity.h"
#include "network/HttpDownloader.h"

// Network catalogs share input, child screens, and transfer lifecycle. Each
// catalog supplies its own feed/auth protocol and navigation destinations.
class CatalogActivity : public UiListActivity {
 public:
  enum class State {
    CHECK_WIFI,
    WIFI_SELECTION,
    SEARCH_INPUT,
    LOADING,
    BROWSING,
    DOWNLOADING,
    ERROR,
    PLUGIN_PICKER,
    LIST_PICKER,
    DONE,
    NO_TOKEN,
    AUTH
  };

  void onEnter() override;
  void onExit() override;
  void render(RenderLock&& lock) override;

 protected:
  using UiListActivity::UiListActivity;
  static constexpr freeink::ui::ActionId ACTION_SEARCH = ACTION_USER;
  static constexpr freeink::ui::ActionId ACTION_CANCEL = ACTION_USER + 1;

  State state = State::LOADING;
  unsigned long doneAt = 0;  // millis() when State::DONE was entered
  std::string errorMessage, statusMessage;
  size_t downloadProgress = 0, downloadTotal = 0;
  bool cancelDownload = false;
  // Error status the server sent to the last downloadFile() GET; 0 when it
  // sent none (success, no answer, or a local failure). Read it right after the call.
  int lastDownloadStatus = 0;

  virtual void startBrowse() = 0;
  virtual void retryBrowse() { startBrowse(); }
  virtual bool hasSearch() const = 0;
  virtual void performSearch(const std::string& query) = 0;
  virtual void downloadFinished(bool cancelled) = 0;
  // The band under the header, for a catalog that is one of a screen's top tabs (ringTopTabCount()
  // > 0). Built right after the header, before the catalog's own content.
  virtual void buildTopBand(UiScreen& screen) {}
  // The restart that frees the Wi-Fi heap on exit. Default lands on Home; a catalog reached from
  // a tab lands back on that tab.
  virtual void restartAfterWifi();
  virtual void wifiSelectionCancelled();
  // Initial keyboard text when search opens (refining the active query).
  virtual std::string searchPrefill() const { return {}; }

  bool handleCustomInput() override;
  void navigateButtons() override;
  // Only work in progress keeps the device awake: a connection, fetch,
  // transfer, sign-in poll, or child flow (Wi-Fi picker, search keyboard).
  // Settled screens (lists, pickers, errors, done, not signed in) may auto-sleep.
  // The glyph slab stays off while a download holds it suspended (see beginDownload()).
  bool wantsGlyphSlab() const override { return !slabSuspended; }
  bool preventAutoSleep() override {
    return state == State::CHECK_WIFI || state == State::WIFI_SELECTION || state == State::SEARCH_INPUT ||
           state == State::LOADING || state == State::DOWNLOADING || state == State::AUTH;
  }
  static bool wifiConnected();
  // `detail` (e.g. "HTTP 404") follows the message when not empty.
  void fail(StrId message, const std::string& detail = {});
  void beginLoading();
  // Enters State::DONE; the subclass closes it on input or once doneExpired().
  void showDone() {
    state = State::DONE;
    doneAt = millis();
    requestUpdate();
  }
  bool doneExpired() const { return state == State::DONE && successScreenExpired(doneAt); }
  void checkAndConnectWifi();
  // Frees the resident SD fonts so the first TLS fetch has room, then calls startBrowse().
  void startBrowseOnline();
  void launchWifiSelection();
  void launchSearch();
  void beginDownload(const std::string& title);
  // `detail` (e.g. "HTTP 404") follows the failure message when not empty.
  void finishDownload(HttpDownloader::DownloadError result, const std::string& detail = {});
  // For a successful download that does not end in finishDownload().
  void resumeGlyphSlab();
  // postBody non-null turns the transfer into a POST of that body (e.g. an
  // LCP license to the fulfillment service), with postContentType as its
  // Content-Type. Same heap gating and cancel/progress pump either way.
  HttpDownloader::DownloadError downloadFile(const std::string& url, const std::string& dest,
                                             const std::string& user = {}, const std::string& password = {},
                                             const std::vector<HttpDownloader::Header>& headers = {},
                                             const std::string* postBody = nullptr,
                                             const char* postContentType = nullptr);
  void screenHeader(UiScreen& screen, const char* title);
  bool buildStatusScreen(UiScreen& screen, bool boldError = true, bool showDownloadTotal = false);

 private:
  static void onSearchEvent(const freeink::ui::ActionEvent&, void* user);
  static void onCancelEvent(const freeink::ui::ActionEvent&, void* user);
  void onDownloadProgress(size_t downloaded, size_t total);
  // Download input consumes home gestures before ActivityManager sees them.
  bool goHomeAfterCancel = false;
  // downloadFile() refused to start for lack of heap: a different message from a transfer that
  // failed, because the remedy differs (leave the screen and come back, rather than retry).
  bool lowHeapRefused = false;
  // The glyph slab is suspended while a download runs (see beginDownload()).
  bool slabSuspended = false;
  bool searchPending = false;  // NavPrevious pressed on a searchable top row
  uint32_t downloadVisit = 0;
  int lastRenderedPercent = -1;
  unsigned long lastProgressUpdateMs = 0;
};
