#include "CrossPointWebServer.h"

#include <ArduinoJson.h>
#include <BoardConfig.h>
#include <DeviceSecret.h>
#include <DirListing.h>
#include <FsHelpers.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <HiddenItems.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <VectorFontSupport.h>
#include <WiFi.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <fcntl.h>
#include <lwip/sockets.h>
#include <unistd.h>
#include <wolfssl/wolfcrypt/hash.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include "BookStats.h"
#include "ChunkedReply.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "OpdsServerStore.h"
#include "ProtectedPaths.h"
#include "ReadingStatsStore.h"
#include "SdCardFontSystem.h"
#include "SettingsList.h"
#include "WebDAVHandler.h"
#include "WifiCredentialStore.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "html/FilesPageHtml.generated.h"
#include "html/HomePageHtml.generated.h"
#include "html/InsightsPageHtml.generated.h"
#include "html/SettingsPageHtml.generated.h"
#include "html/assets/iconsSvg.generated.h"
#include "html/assets/matcha_iconSvg.generated.h"
#include "html/assets/webCss.generated.h"
#include "html/js/epub_optimizerJs.generated.h"
#include "html/js/jszip_minJs.generated.h"
#include "html/js/plugin_hostJs.generated.h"
#include "stats/StatsEditor.h"
#include "util/BookCacheUtils.h"
#include "util/BookInsights.h"
#include "util/DeleteUtils.h"
#include "util/DictionaryRegistry.h"
#include "util/FirmwareIdentity.h"
#include "util/RenameWithState.h"
#include "util/TaskWatchdog.h"
#include "util/UrlUtils.h"

namespace {
// Arduino's WebServer retains parsed request arguments until the next request.
// For JSON POSTs, that includes the complete "plain" body. Expose a narrowly
// scoped release operation so large request bodies do not remain resident
// between requests, and so outbound TLS can reuse that memory immediately.
// It also closes a client whose reply stalls.
class CrossPointHttpServer final : public WebServer {
 public:
  explicit CrossPointHttpServer(uint16_t port) : WebServer(port) {}

  void releaseRequestArguments() {
    if (_currentArgs) {
      delete[] _currentArgs;
      _currentArgs = nullptr;
    }
    _currentArgCount = 0;

    if (_postArgs) {
      delete[] _postArgs;
      _postArgs = nullptr;
    }
    _postArgsLen = 0;
  }

#ifndef SIMULATOR  // the simulator's WebServer has none of these hooks
  // WebServer serves one client at a time and waits up to 5 s (HTTP_MAX_DATA_WAIT) for an accepted
  // client to send its request. Browsers open spare connections that stay silent until needed --
  // Safari on the hotspot does -- and each one at the head of the queue holds every real request
  // back for 5 s, long enough for iOS to decide the network does not work. On a local link a request
  // follows its connect within milliseconds, so a client silent for longer is dropped; the browser
  // opens a new connection when it needs one.
  void handleClient() override {
    if (_currentStatus == HC_WAIT_READ && millis() - _statusChange > IDLE_CLIENT_MS && !_currentClient.available()) {
      LOG_DBG("WEB", "Dropped a connection that sent no request");
      _currentClient.stop();
      _currentStatus = HC_NONE;
    }
    WebServer::handleClient();
  }

 protected:
  // WebServer ignores short writes, and a write comes back short only after about 10 s without
  // progress (NetworkClient retries 10 x 1 s): the client stopped reading, e.g. a phone that left the
  // hotspot. Close it, so the rest of the response returns at once instead of costing another 10 s
  // per write on the main loop.
  size_t _currentClientWrite(const char* data, const size_t length) override {
    return closeIfStalled(_currentClient.write(data, length), length);
  }
  size_t _currentClientWrite_P(PGM_P data, const size_t length) override {
    return closeIfStalled(_currentClient.write_P(data, length), length);
  }

 private:
  static constexpr unsigned long IDLE_CLIENT_MS = 1000;

  size_t closeIfStalled(const size_t written, const size_t length) {
    if (written < length && _currentClient.connected()) {
      LOG_ERR("WEB", "Client stopped reading (%u of %u bytes sent); closing the connection",
              static_cast<unsigned>(written), static_cast<unsigned>(length));
      _currentClient.stop();
    }
    return written;
  }
#endif
};

constexpr uint16_t LOCAL_UDP_PORT = 8134;

// Static pointer for WebSocket callback (WebSocketsServer requires C-style callback)
CrossPointWebServer* wsInstance = nullptr;

// WebSocket upload state
HalFile wsUploadFile;
String wsUploadFileName;
String wsUploadPath;
size_t wsUploadSize = 0;
size_t wsUploadReceived = 0;
unsigned long wsUploadStartTime = 0;
bool wsUploadInProgress = false;
uint8_t wsUploadClientNum = 255;  // 255 = no active upload client
size_t wsLastProgressSent = 0;
String wsLastCompleteName;
size_t wsLastCompleteSize = 0;
unsigned long wsLastCompleteAt = 0;
// millis() of each client's last event, 0 for a free slot.
uint32_t wsLastActivity[WEBSOCKETS_SERVER_CLIENT_MAX] = {};

String wsUploadFilePath() {
  String filePath = wsUploadPath;
  if (!filePath.endsWith("/")) filePath += "/";
  filePath += wsUploadFileName;
  return filePath;
}

// A client that vanishes mid-upload (phone asleep, Wi-Fi lost) would keep its
// slot and the upload lock until TCP gives up. Clients send START right after
// connecting and then data without pause, so close one that has sent nothing
// for two minutes; a browser runs timers in a hidden tab only once a minute.
// A ping heartbeat would not do: the Calibre plugin does not answer pings while
// it uploads.
constexpr uint32_t WS_IDLE_TIMEOUT_MS = 120000;

void closeIdleWsClients(WebSocketsServer& ws) {
  const uint32_t now = millis();
  for (uint8_t i = 0; i < WEBSOCKETS_SERVER_CLIENT_MAX; i++) {
    if (wsLastActivity[i] == 0) {
      // Time a new client from its first sight, so one that never finishes the
      // handshake (and so never raises an event) is closed too.
      if (ws.clientIsConnected(i)) wsLastActivity[i] = now;
    } else if (now - wsLastActivity[i] > WS_IDLE_TIMEOUT_MS && ws.clientIsConnected(i)) {
      LOG_INF("WS", "Client %u sent nothing for %u s, closing it", i, (unsigned)(WS_IDLE_TIMEOUT_MS / 1000));
      ws.disconnect(i);  // Its DISCONNECTED event frees the slot's time
    }
  }
}

String normalizeWebPath(const String& inputPath) {
  if (inputPath.isEmpty() || inputPath == "/") {
    return "/";
  }
  std::string normalized = FsHelpers::normalisePath(inputPath.c_str());
  String result = normalized.c_str();
  if (result.isEmpty()) {
    return "/";
  }
  if (!result.startsWith("/")) {
    result = "/" + result;
  }
  if (result.length() > 1 && result.endsWith("/")) {
    result = result.substring(0, result.length() - 1);
  }
  return result;
}

// Only the filesystem's own bookkeeping is off-limits. A dot prefix is not a
// protection marker: macOS strews `.Spotlight-V100`, `.Trashes` and `.fseventsd`
// over the card, the listing already shows them when "Show hidden files" is on,
// and treating every dot entry as protected is what made them undeletable.
// Matches the on-device browser, which only ever special-cases
// "System Volume Information".
bool isProtectedItemName(const String& name) {
  for (const auto* item : FsHelpers::HIDDEN_ITEMS) {
    if (name.equals(item)) {
      return true;
    }
  }
  return false;
}

// The handlers below check the item they act on, but a protected directory's *contents* are just
// as off-limits: without this, "/System Volume Information/<file>" reaches the filesystem because
// only the last component is a plain name.
bool pathHasProtectedComponent(const String& path) {
  int start = 0;
  while (start < static_cast<int>(path.length())) {
    int end = path.indexOf('/', start);
    if (end < 0) end = static_cast<int>(path.length());
    if (end > start && isProtectedItemName(path.substring(start, end))) return true;
    start = end + 1;
  }
  return false;
}

// True if key is one of the comma-separated names in list.
bool listContainsKey(const String& list, const char* key) {
  const size_t keyLen = strlen(key);
  for (const char* p = list.c_str(); *p;) {
    const char* comma = strchr(p, ',');
    const size_t len = comma ? static_cast<size_t>(comma - p) : strlen(p);
    if (len == keyLen && strncmp(p, key, len) == 0) return true;
    if (!comma) break;
    p = comma + 1;
  }
  return false;
}

}  // namespace

// File listing page template - now using generated headers:
// - HomePageHtml (from html/HomePage.html)
// - FilesPageHeaderHtml (from html/FilesPageHeader.html)
// - FilesPageFooterHtml (from html/FilesPageFooter.html)
CrossPointWebServer::CrossPointWebServer() {}

CrossPointWebServer::~CrossPointWebServer() { stop(); }

void CrossPointWebServer::releaseRequestArguments(WebServer* server) {
  static_cast<CrossPointHttpServer*>(server)->releaseRequestArguments();
}

// One handler for every route. Each WebServer::on() call allocates a handler
// object and a copy of its path; this table stays in flash instead. Matching
// is the same as on(): exact path and method. Unlike on(), a non-multipart
// body is not passed to the upload function, which reads server->upload()
// and would dereference null; it is read like any other POST body.
class CrossPointWebServer::RouteHandler final : public RequestHandler {
 public:
  explicit RouteHandler(CrossPointWebServer& owner) : owner_(owner) {}

  bool canHandle(WebServer&, const HTTPMethod method, const String& uri) override {
    return find(method, uri) != nullptr;
  }
  bool canUpload(WebServer&, const String& uri) override {
    const Route* route = find(HTTP_POST, uri);
    return route && route->upload;
  }
  bool handle(WebServer&, const HTTPMethod method, const String& uri) override {
    const Route* route = find(method, uri);
    if (!route) return false;
    route->handle(owner_);
    return true;
  }
  void upload(WebServer&, const String& uri, HTTPUpload&) override {
    const Route* route = find(HTTP_POST, uri);
    if (route && route->upload) route->upload(owner_);
  }

 private:
  using Action = void (*)(CrossPointWebServer&);
  struct Route {
    const char* path;
    HTTPMethod method;
    Action handle;
    Action upload;  // Multipart file parts, or nullptr
  };

  static const Route* find(const HTTPMethod method, const String& uri) {
    using S = CrossPointWebServer;
    static constexpr Route ROUTES[] = {
        {"/", HTTP_GET, [](S& s) { s.handleRoot(); }, nullptr},
        {"/files", HTTP_GET, [](S& s) { s.handleFileList(); }, nullptr},
        {"/js/jszip.min.js", HTTP_GET, [](S& s) { s.handleJszip(); }, nullptr},
        {"/js/epub-optimizer.js", HTTP_GET,
         [](S& s) {
           sendStaticContent(s.server.get(), epub_optimizerJs, sizeof(epub_optimizerJs), epub_optimizerJsETag,
                             "application/javascript");
         },
         nullptr},
        {"/js/plugin-host.js", HTTP_GET,
         [](S& s) {
           sendStaticContent(s.server.get(), plugin_hostJs, sizeof(plugin_hostJs), plugin_hostJsETag,
                             "application/javascript");
         },
         nullptr},
        {"/assets/web.css", HTTP_GET,
         [](S& s) { sendStaticContent(s.server.get(), webCss, sizeof(webCss), webCssETag, "text/css"); }, nullptr},
        {"/assets/icons.svg", HTTP_GET,
         [](S& s) { sendStaticContent(s.server.get(), iconsSvg, sizeof(iconsSvg), iconsSvgETag, "image/svg+xml"); },
         nullptr},
        {"/assets/matcha-icon.svg", HTTP_GET,
         [](S& s) {
           sendStaticContent(s.server.get(), matcha_iconSvg, sizeof(matcha_iconSvg), matcha_iconSvgETag,
                             "image/svg+xml");
         },
         nullptr},

        {"/api/status", HTTP_GET, [](S& s) { s.handleStatus(); }, nullptr},
        {"/api/files", HTTP_GET, [](S& s) { s.handleFileListData(); }, nullptr},
        {"/download", HTTP_GET, [](S& s) { s.handleDownload(); }, nullptr},
        {"/upload", HTTP_POST, [](S& s) { s.handleUploadPost(s.upload); }, [](S& s) { s.handleUpload(s.upload); }},
        {"/mkdir", HTTP_POST, [](S& s) { s.handleCreateFolder(); }, nullptr},
        {"/rename", HTTP_POST, [](S& s) { s.handleRename(); }, nullptr},
        {"/move", HTTP_POST, [](S& s) { s.handleMove(); }, nullptr},
        {"/delete", HTTP_POST, [](S& s) { s.handleDelete(); }, nullptr},

        {"/settings", HTTP_GET, [](S& s) { s.handleSettingsPage(); }, nullptr},
        {"/api/settings", HTTP_GET, [](S& s) { s.handleGetSettings(); }, nullptr},
        {"/api/settings", HTTP_POST, [](S& s) { s.handlePostSettings(); }, nullptr},

        {"/insights", HTTP_GET, [](S& s) { s.handleInsightsPage(); }, nullptr},
        {"/api/insights/books", HTTP_GET, [](S& s) { s.handleGetStatsBooks(); }, nullptr},
        {"/api/insights/book", HTTP_GET, [](S& s) { s.handleGetStatsBook(); }, nullptr},
        {"/api/insights/day", HTTP_POST, [](S& s) { s.handlePostStatsDay(); }, nullptr},

        {"/fonts", HTTP_GET, [](S& s) { s.handleFontsPage(); }, nullptr},
        {"/api/fonts", HTTP_GET, [](S& s) { s.handleFontList(); }, nullptr},
        {"/api/fonts/upload", HTTP_POST, [](S& s) { s.handleFontUpload(); }, [](S& s) { s.handleFontUploadData(); }},
        {"/api/fonts/delete", HTTP_POST, [](S& s) { s.handleFontDelete(); }, nullptr},

        {"/api/opds", HTTP_GET, [](S& s) { s.handleGetOpdsServers(); }, nullptr},
        {"/api/opds", HTTP_POST, [](S& s) { s.handlePostOpdsServer(); }, nullptr},
        {"/api/opds/delete", HTTP_POST, [](S& s) { s.handleDeleteOpdsServer(); }, nullptr},

        // Browser-side plugins (JS on the SD card) + their generic capabilities.
        {"/api/plugins", HTTP_GET, [](S& s) { s.handlePluginList(); }, nullptr},
        {"/plugin", HTTP_GET, [](S& s) { s.handlePluginFile(); }, nullptr},
        {"/plugins", HTTP_GET, [](S& s) { s.handlePluginsPage(); }, nullptr},
        {"/plugins-run", HTTP_GET, [](S& s) { s.handlePluginRunnerPage(); }, nullptr},
        {"/api/plugin-jobs", HTTP_POST, [](S& s) { s.handlePluginJobSubmit(); }, nullptr},
        {"/api/plugin-jobs/claim", HTTP_GET, [](S& s) { s.handlePluginJobClaim(); }, nullptr},
        {"/api/plugin-jobs/complete", HTTP_POST, [](S& s) { s.handlePluginJobComplete(); }, nullptr},
        {"/api/plugin-jobs/status", HTTP_GET, [](S& s) { s.handlePluginJobStatus(); }, nullptr},
        {"/api/relay", HTTP_POST, [](S& s) { s.handleRelay(); }, nullptr},
        {"/api/crypto", HTTP_POST, [](S& s) { s.handleCrypto(); }, nullptr},
        {"/api/fetch", HTTP_POST, [](S& s) { s.handleFetch(); }, nullptr},
        {"/api/book-key", HTTP_POST, [](S& s) { s.handleBookKey(); }, nullptr},
        {"/api/plugin-fs", HTTP_POST, [](S& s) { s.handlePluginFs(); }, [](S& s) { s.handlePluginFsUpload(); }},

        {"/api/wifi", HTTP_GET, [](S& s) { s.handleGetWifiNetworks(); }, nullptr},
        {"/api/wifi", HTTP_POST, [](S& s) { s.handlePostWifiNetwork(); }, nullptr},
        {"/api/wifi/delete", HTTP_POST, [](S& s) { s.handleDeleteWifiNetwork(); }, nullptr},
    };
    for (const Route& route : ROUTES) {
      if (route.method == method && uri == route.path) return &route;
    }
    return nullptr;
  }

  CrossPointWebServer& owner_;
};

void CrossPointWebServer::begin(GfxRenderer& renderer) {
  if (running) {
    LOG_DBG("WEB", "Web server already running");
    return;
  }

  // Check if we have a valid network connection (either STA connected or AP mode)
  const wifi_mode_t wifiMode = WiFi.getMode();
  const bool isStaConnected = (wifiMode & WIFI_MODE_STA) && (WiFi.status() == WL_CONNECTED);
  const bool isInApMode = (wifiMode & WIFI_MODE_AP) != 0;

  if (!isStaConnected && !isInApMode) {
    LOG_DBG("WEB", "Cannot start webserver - no valid network (mode=%d, status=%d)", wifiMode, WiFi.status());
    return;
  }

  {
    RenderLock lock;
    // Any transfer route can replace or delete a file that a loaded font reads.
    sdFontSystem.releaseForStorage(renderer);
  }

  // Store AP mode flag for later use (e.g., in handleStatus)
  apMode = isInApMode;

  LOG_DBG("WEB", "[MEM] Free heap before begin: %d bytes", ESP.getFreeHeap());
  LOG_DBG("WEB", "Network mode: %s", apMode ? "AP" : "STA");

  LOG_DBG("WEB", "Creating web server on port %d...", port);
  server.reset(new (std::nothrow) CrossPointHttpServer(port));
  if (!server) {
    LOG_ERR("WEB", "Not enough memory for HTTP server");
    return;
  }

  // Disable WiFi sleep to improve responsiveness and prevent 'unreachable' errors.
  // This is critical for reliable web server operation on ESP32.
  WiFi.setSleep(false);
  // Default varies by ESP32 core version. The activity's loss-recovery loop
  // relies on driver retries during transient disconnects.
  WiFi.setAutoReconnect(true);

  // Note: WebServer class doesn't have setNoDelay() in the standard ESP32 library.
  // We rely on disabling WiFi sleep for responsiveness.

  LOG_DBG("WEB", "[MEM] Free heap after WebServer allocation: %d bytes", ESP.getFreeHeap());

  if (!server) {
    LOG_ERR("WEB", "Failed to create WebServer!");
    return;
  }

  // Add Access-Control-Allow-* headers to every response so web-based clients
  // and PWAs on other origins can use the HTTP API. Preflight OPTIONS requests
  // are answered in handleNotFound().
  server->enableCORS(true);

  // Redirect captive-portal checks to the home page so the OS opens it (see
  // https://en.wikipedia.org/wiki/Captive_portal#Detection). This runs before
  // the handlers because WebDAV claims every GET. Checks are GET or HEAD; other
  // methods are never redirected, as their body is already handled by then.
  // Host comes from the collected headers: hostHeader() keeps the last value.
  if (apMode) {
    server->addMiddleware([](WebServer& s, Middleware::Callback next) {
      const bool check = s.method() == HTTP_GET || s.method() == HTTP_HEAD;
      if (!check || !UrlUtils::isForeignHost(s.header("Host").c_str())) return next();
      s.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
      s.send(302, "text/plain", "");
      return true;
    });
  }

  // Setup routes
  LOG_DBG("WEB", "Setting up routes...");
  // Owned and deleted by the WebServer (stop() resets it), so a raw nothrow new.
  auto* routes = new (std::nothrow) RouteHandler(*this);
  if (!routes) {
    LOG_ERR("WEB", "OOM: route handler, server not started");
    server.reset();
    return;
  }
  server->addHandler(routes);
  server->onNotFound([this] { handleNotFound(); });
  LOG_DBG("WEB", "[MEM] Free heap after route setup: %d bytes", ESP.getFreeHeap());

  // Collect WebDAV headers and register handler
  // If-None-Match is collected so static pages and plugin files can answer conditional GETs with 304,
  // and Host for the captive-portal check
  const char* collectedHeaders[] = {"Depth",      "Destination", "Overwrite",     "If",
                                    "Lock-Token", "Timeout",     "If-None-Match", "Host"};
  server->collectHeaders(collectedHeaders, 8);
  if (auto* davHandler = new (std::nothrow) WebDAVHandler()) {
    server->addHandler(davHandler);  // WebServer owns the handler after registration.
    LOG_DBG("WEB", "WebDAV handler initialized");
  } else {
    LOG_ERR("WEB", "Not enough memory for WebDAV; continuing without it");
  }

  server->begin();

  // Start WebSocket server for fast binary uploads
  LOG_DBG("WEB", "Starting WebSocket server on port %d...", wsPort);
  wsServer = makeUniqueNoThrow<WebSocketsServer>(wsPort);
  std::fill(std::begin(wsLastActivity), std::end(wsLastActivity), 0);
  if (wsServer) {
    wsInstance = const_cast<CrossPointWebServer*>(this);
    wsServer->begin();
    wsServer->onEvent(wsEventCallback);
    LOG_DBG("WEB", "WebSocket server started");
  } else {
    LOG_ERR("WEB", "Not enough memory for WebSocket uploads; HTTP file browsing remains available");
  }

  openDiscoverySocket();
  LOG_DBG("WEB", "Discovery UDP %s on port %d", discoverySocket >= 0 ? "enabled" : "failed", LOCAL_UDP_PORT);

  // Do not subscribe the serving task to the task watchdog. Arduino WebServer
  // permits five-second client and ACK waits, which can consume the entire
  // default watchdog window on a weak connection. The interrupt watchdog still
  // catches hard CPU lockups, matching the rest of the application lifecycle.

  running = true;

  LOG_DBG("WEB", "Web server started on port %d", port);
  // Show the correct IP based on network mode
  const String ipAddr = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  LOG_DBG("WEB", "Access at http://%s/", ipAddr.c_str());
  LOG_DBG("WEB", "WebSocket at ws://%s:%d/", ipAddr.c_str(), wsPort);
  LOG_DBG("WEB", "[MEM] Free heap after server.begin(): %d bytes", ESP.getFreeHeap());
}

void CrossPointWebServer::suspendTransferServices() {
  // Leave the WebSocket server alone mid-upload; killing it would abort the
  // transfer. The fetch just stalls that upload until it completes.
  if (wsServer && !wsUploadInProgress) {
    wsServer->close();
    wsServer.reset();
  }
  closeDiscoverySocket();
  LOG_DBG("WEB", "Transfer services suspended, heap %u, max block %u", (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap());
}

void CrossPointWebServer::resumeTransferServices() {
  if (!running) return;
  if (!wsServer) {
    auto* ws = new (std::nothrow) WebSocketsServer(wsPort);
    if (ws) {
      wsServer.reset(ws);
      std::fill(std::begin(wsLastActivity), std::end(wsLastActivity), 0);
      wsServer->begin();
      wsServer->onEvent(wsEventCallback);
    } else {
      LOG_ERR("WEB", "OOM: WebSocket server restart");
    }
  }
  openDiscoverySocket();
  LOG_DBG("WEB", "Transfer services resumed, heap %u, max block %u", (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap());
}

bool CrossPointWebServer::dropUploadIfCancelled() const {
  if (!uploadCancelCheck || !uploadCancelCheck()) return false;
  // WebServer's next read of the body then fails and it raises UPLOAD_FILE_ABORTED.
  server->client().stop();
  return true;
}

void CrossPointWebServer::abortWsUpload(const char* tag) {
  // Explicit close() required: file-scope global persists beyond function scope
  wsUploadFile.close();
  const String filePath = wsUploadFilePath();
  if (Storage.remove(filePath.c_str())) {
    LOG_DBG(tag, "Deleted incomplete upload: %s", filePath.c_str());
  } else {
    LOG_DBG(tag, "Failed to delete incomplete upload: %s", filePath.c_str());
  }
  wsUploadInProgress = false;
  wsUploadClientNum = 255;
  wsLastProgressSent = 0;
}

void CrossPointWebServer::stop() {
  if (!running || !server) {
    LOG_DBG("WEB", "stop() called but already stopped (running=%d, server=%p)", running, server.get());
    return;
  }

  LOG_DBG("WEB", "STOP INITIATED - setting running=false first");
  running = false;  // Set this FIRST to prevent handleClient from using server

  LOG_DBG("WEB", "[MEM] Free heap before stop: %d bytes", ESP.getFreeHeap());

  // Close any in-progress WebSocket upload and remove partial file
  if (wsUploadInProgress && wsUploadFile) {
    abortWsUpload("WEB");
  }

  // Stop WebSocket server
  if (wsServer) {
    LOG_DBG("WEB", "Stopping WebSocket server...");
    wsServer->close();
    wsServer.reset();
    wsInstance = nullptr;
    LOG_DBG("WEB", "WebSocket server stopped");
  }

  closeDiscoverySocket();

  // Brief delay to allow any in-flight handleClient() calls to complete
  delay(20);

  server->stop();
  LOG_DBG("WEB", "[MEM] Free heap after server->stop(): %d bytes", ESP.getFreeHeap());

  // Brief delay before deletion
  delay(10);

  server.reset();
  LOG_DBG("WEB", "Web server stopped and deleted");
  LOG_DBG("WEB", "[MEM] Free heap after delete server: %d bytes", ESP.getFreeHeap());

  // Note: Static upload variables (uploadFileName, uploadPath, uploadError) are declared
  // later in the file and will be cleared when they go out of scope or on next upload
  LOG_DBG("WEB", "[MEM] Free heap final: %d bytes", ESP.getFreeHeap());
}

void CrossPointWebServer::handleClient() {
  static unsigned long lastDebugPrint = 0;

  // Check running flag FIRST before accessing server
  if (!running) {
    return;
  }

  // Double-check server pointer is valid
  if (!server) {
    LOG_DBG("WEB", "WARNING: handleClient called with null server!");
    return;
  }

  // Print debug every 10 seconds to confirm handleClient is being called
  if (millis() - lastDebugPrint > 10000) {
    LOG_DBG("WEB", "handleClient active, server running on port %d", port);
    lastDebugPrint = millis();
  }

  server->handleClient();
  // WebServer otherwise keeps the last request's argument strings allocated
  // until another request arrives. They are no longer observable once its
  // handler returns, so release them now instead of retaining a JSON body.
  releaseRequestArguments(server.get());

  // Handle WebSocket events
  if (wsServer) {
    wsServer->loop();
    closeIdleWsClients(*wsServer);
  }

  answerDiscovery();
}

// Discovery uses a plain socket: NetworkUDP keeps a 1,460-byte send buffer
// while it is open, for a reply of a few dozen bytes.
void CrossPointWebServer::openDiscoverySocket() {
  if (discoverySocket >= 0) return;
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return;
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(LOCAL_UDP_PORT);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
    close(fd);
    return;
  }
  discoverySocket = fd;
}

void CrossPointWebServer::closeDiscoverySocket() {
  if (discoverySocket < 0) return;
  close(discoverySocket);
  discoverySocket = -1;
}

// Answers a "hello" broadcast with the device name and WebSocket port.
void CrossPointWebServer::answerDiscovery() const {
  if (discoverySocket < 0) return;
  char buffer[16];
  sockaddr_in from = {};
  socklen_t fromLen = sizeof(from);
  const int len =
      recvfrom(discoverySocket, buffer, sizeof(buffer) - 1, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
  if (len <= 0) return;
  buffer[len] = '\0';
  if (strcmp(buffer, "hello") != 0) return;
  const char* hostname = WiFi.getHostname();
  char message[96];
  // "crosspoint" is the discovery token the Calibre plugin matches, not the device's name; keep it.
  const int messageLen = snprintf(message, sizeof(message), "crosspoint (on %s);%u",
                                  hostname && hostname[0] ? hostname : "crosspoint", static_cast<unsigned>(wsPort));
  if (messageLen <= 0) return;
  sendto(discoverySocket, message, std::min(static_cast<size_t>(messageLen), sizeof(message) - 1), 0,
         reinterpret_cast<sockaddr*>(&from), fromLen);
}

CrossPointWebServer::WsUploadStatus CrossPointWebServer::getWsUploadStatus() const {
  WsUploadStatus status;
  status.inProgress = wsUploadInProgress;
  status.received = wsUploadReceived;
  status.total = wsUploadSize;
  status.filename = wsUploadFileName.c_str();
  status.lastCompleteName = wsLastCompleteName.c_str();
  status.lastCompleteSize = wsLastCompleteSize;
  status.lastCompleteAt = wsLastCompleteAt;
  return status;
}

// If-None-Match carries a comma-separated list and may use weak validators (W/"..."), so a
// strict equality test misses cache hits browsers legitimately send and re-downloads the page.
static bool ifNoneMatchMatches(const String& header, const char* etag) {
  if (header.isEmpty()) return false;
  int start = 0;
  while (start <= static_cast<int>(header.length())) {
    int comma = header.indexOf(',', start);
    if (comma < 0) comma = static_cast<int>(header.length());
    String candidate = header.substring(start, comma);
    candidate.trim();
    if (candidate.startsWith("W/")) candidate = candidate.substring(2);
    if (candidate == "*" || candidate == etag) return true;
    start = comma + 1;
  }
  return false;
}

// Below this much free heap, a large asset is refused instead of attempted. lwIP allocates its
// send buffers from the same heap, and when it cannot, send() returns EAGAIN: NetworkClient then
// retries ten times at a one-second select() each, per chunk, with the main loop blocked
// throughout -- a single asset turns into a multi-second freeze and the page never arrives.
// Measured on device: 28 KB of gzipped JS served fine at 26 KB free / 22 KB largest block, and
// wedged at 14 KB free / 7.6 KB largest. The floor sits between the two.
static constexpr size_t MIN_FREE_HEAP_FOR_LARGE_ASSET = 20 * 1024;
// Only assets big enough to matter are gated; a few hundred bytes of HTML always goes out, so an
// error page can still be delivered on the heap that refused the asset.
static constexpr size_t LARGE_ASSET_BYTES = 8 * 1024;

void CrossPointWebServer::sendStaticContent(WebServer* server, const char* data, size_t len, const char* etag,
                                            const char* contentType) {
  if (strcmp(contentType, "text/html") == 0) {
    // Read by the page header to hide the Plugins link; sent on 304 too, so it
    // stays current on every navigation without an extra request.
    server->sendHeader("Set-Cookie", SETTINGS.pluginsEnabled ? "cpPlugins=1; Path=/; SameSite=Strict"
                                                             : "cpPlugins=0; Path=/; SameSite=Strict");
  }
  // Content is baked into flash at build time, so the ETag is stable for the
  // lifetime of a firmware image. Honor If-None-Match with a 304 so browsers
  // reuse their cache instead of re-downloading on every navigation.
  if (ifNoneMatchMatches(server->header("If-None-Match"), etag)) {
    server->sendHeader("ETag", etag);
    server->sendHeader("Cache-Control", "no-cache");
    server->send(304);
    return;
  }
  // Checked AFTER the 304 path: a conditional GET that can be answered with an empty response
  // costs nothing and must keep working however tight the heap is.
  if (len >= LARGE_ASSET_BYTES && ESP.getFreeHeap() < MIN_FREE_HEAP_FOR_LARGE_ASSET) {
    LOG_ERR("WEB", "Refusing %u-byte asset: free heap %u < %u; would stall the socket", static_cast<unsigned>(len),
            static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(MIN_FREE_HEAP_FOR_LARGE_ASSET));
    // 503 + Retry-After rather than a silent failure: the browser reports it, and a reload once
    // the reader has released its caches usually succeeds.
    server->sendHeader("Retry-After", "5");
    server->send(503, "text/plain", "Low memory, retry");
    return;
  }
  server->sendHeader("Content-Encoding", "gzip");
  server->sendHeader("ETag", etag);
  // no-cache: the browser may cache, but must revalidate (conditional GET)
  // before reuse — this is what unlocks 304 responses.
  server->sendHeader("Cache-Control", "no-cache");
  server->send_P(200, contentType, data, len);
}

void CrossPointWebServer::handleRoot() const {
  sendStaticContent(server.get(), HomePageHtml, sizeof(HomePageHtml), HomePageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served root page");
}

void CrossPointWebServer::handleJszip() const {
  sendStaticContent(server.get(), jszip_minJs, jszip_minJsCompressedSize, jszip_minJsETag, "application/javascript");
  LOG_DBG("WEB", "Served jszip.min.js");
}

void CrossPointWebServer::handleNotFound() const {
  // CORS preflight: routes are registered per-method, so OPTIONS requests land
  // here. The Access-Control-Allow-* headers are added by enableCORS().
  if (server->method() == HTTP_OPTIONS) {
    server->send(204, "text/plain", "");
    return;
  }

  String message = "404 Not Found\n\n";
  message += "URI: " + server->uri() + "\n";
  server->send(404, "text/plain", message);
}

void CrossPointWebServer::handleStatus() const {
  // Get correct IP based on AP vs STA mode
  const String ipAddr = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();

  JsonDocument doc;
  doc["version"] = CROSSPOINT_VERSION;
  doc["firmwareFamily"] = firmwareidentity::FAMILY;
  doc["pluginApi"] = firmwareidentity::PLUGIN_API_VERSION;
  doc["pluginCapabilities"] = firmwareidentity::PLUGIN_CAPABILITIES;
  doc["ip"] = ipAddr;
  doc["mode"] = apMode ? "AP" : "STA";
  doc["rssi"] = apMode ? 0 : WiFi.RSSI();
  doc["freeHeap"] = ESP.getFreeHeap();
  doc["uptime"] = millis() / 1000;
  // Tells the EPUB optimizer to keep the book's TTF/OTF fonts (BookFontSystem).
  doc["embeddedFonts"] = CROSSPOINT_VECTOR_FONTS != 0;
  // ?plugin=<name> adds a stable device ID for that plugin: sha256(secret ||
  // name). Not reversible to any hardware ID, and different per plugin.
  String plugin = server->arg("plugin");
  plugin.toLowerCase();  // FAT folder names ignore case
  uint8_t secret[32];
  if (!plugin.isEmpty() && plugin.length() <= 64 && deviceSecret(secret)) {
    uint8_t input[32 + 64];
    memcpy(input, secret, sizeof(secret));
    memcpy(input + sizeof(secret), plugin.c_str(), plugin.length());
    uint8_t hash[32];
    if (wc_Sha256Hash(input, sizeof(secret) + plugin.length(), hash) == 0) {
      char hex[65];
      for (size_t i = 0; i < sizeof(hash); i++) snprintf(hex + 2 * i, 3, "%02x", hash[i]);
      doc["deviceId"] = hex;
    }
  }
#if FREEINK_DEVICE_X4 || FREEINK_DEVICE_X3
  doc["device"] = gpio.deviceIsX3() ? "X3" : "X4";
#else
  doc["device"] = BoardConfig::ACTIVE.name;
#endif
  {
    // Portrait reading area, for the upload page's image optimizer: the panel minus the bezel
    // insets, the reader's screen margin, and at the bottom the status bar when it is taller
    // (EpubReaderActivity::readerBottomReserve, horizontal text).
    const auto& board = BoardConfig::ACTIVE;
    const auto& inset = board.viewableInsets;
    const int margin = SETTINGS.screenMargin;
    const int portraitW = std::min(board.displayWidth, board.displayHeight);
    const int portraitH = std::max(board.displayWidth, board.displayHeight);
    JsonObject viewport = doc["viewport"].to<JsonObject>();
    viewport["width"] = portraitW - inset.left - inset.right - 2 * margin;
    const int bottom = std::max(margin, static_cast<int>(UITheme::getInstance().getStatusBarHeight()));
    viewport["height"] = portraitH - inset.top - inset.bottom - margin - bottom;
  }

  char snBuf[33] = {0};
  bool valid = false;
#if !CONFIG_IDF_TARGET_ESP32
  // Classic ESP32's efuse table has no USER_DATA block (C3/S3 only)
  if (esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, snBuf, 256) == ESP_OK) {
    valid = snBuf[0] != '\0' && snBuf[0] != (char)0xFF;
    for (int i = 0; i < 32 && snBuf[i] != '\0'; i++) {
      if (!std::isprint(static_cast<unsigned char>(snBuf[i]))) {
        valid = false;
        break;
      }
    }
  }
#endif

  if (valid) {
    doc["serial"] = snBuf;
  } else {
    doc["serial"] = "Not found";
  }

  String response;
  serializeJson(doc, response);
  server->send(200, "application/json", response);
}

bool CrossPointWebServer::scanFiles(const char* path, const std::function<void(FileInfo)>& callback) const {
  HalFile root = Storage.open(path);
  if (!root) {
    LOG_DBG("WEB", "Failed to open directory: %s", path);
    return !Storage.exists(path);  // a folder that is there but does not open is not empty
  }

  if (!root.isDirectory()) {
    LOG_DBG("WEB", "Not a directory: %s", path);
    root.close();
    return true;
  }

  LOG_DBG("WEB", "Scanning files in: %s", path);

  HalFile file = root.openNextFile();
  char name[500];
  while (file) {
    file.getName(name, sizeof(name));
    auto fileName = String(name);

    // Dot entries are a display preference and come back with "Show hidden
    // files"; the filesystem's own bookkeeping folders stay out of the listing
    // either way.
    bool shouldHide = !SETTINGS.showHiddenFiles && fileName.startsWith(".");
    if (!shouldHide) {
      for (const auto* item : FsHelpers::HIDDEN_ITEMS) {
        if (fileName.equals(item)) {
          shouldHide = true;
          break;
        }
      }
    }

    if (!shouldHide) {
      FileInfo info;
      info.name = fileName;
      info.isDirectory = file.isDirectory();

      if (info.isDirectory) {
        info.size = 0;
        info.isEpub = false;
      } else {
        info.size = file.size();
        info.isEpub = isEpubFile(info.name);
      }

      callback(info);
    }

    file.close();
    yield();                          // Yield to allow WiFi and other tasks to process during long scans
    resetTaskWatchdogIfSubscribed();  // Reset watchdog to prevent timeout on large directories
    file = root.openNextFile();
  }
  const bool complete = !listingCutShort(root);
  if (!complete) LOG_ERR("WEB", "Listing of %s cut short", path);
  root.close();
  return complete;
}

bool CrossPointWebServer::isEpubFile(const String& filename) const { return FsHelpers::hasEpubExtension(filename); }

void CrossPointWebServer::handleFileList() const {
  sendStaticContent(server.get(), FilesPageHtml, sizeof(FilesPageHtml), FilesPageHtmlETag, "text/html");
}

void CrossPointWebServer::handleFileListData() const {
  // Get current path from query string (default to root)
  String currentPath = "/";
  if (server->hasArg("path")) {
    currentPath = normalizeWebPath(server->arg("path"));
  }
  if (pathHasProtectedComponent(currentPath)) {
    server->send(403, "text/plain", "Cannot access system files");
    return;
  }

  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  ChunkedReply reply(*server);
  reply.write("[");
  bool seenFirst = false;
  bool entryLost = false;
  JsonDocument doc;

  const bool complete = scanFiles(currentPath.c_str(), [&reply, &doc, &seenFirst, &entryLost](const FileInfo& info) {
    doc.clear();
    doc["name"] = info.name;
    doc["size"] = info.size;
    doc["isDirectory"] = info.isDirectory;
    doc["isEpub"] = info.isEpub;
    if (doc.overflowed()) {
      LOG_ERR("WEB", "OOM: file entry JSON for %s", info.name.c_str());
      entryLost = true;
      return;
    }
    if (seenFirst) reply.write(',');
    seenFirst = true;
    serializeJson(doc, reply);
  });
  // An unclosed array fails to parse, so a client does not take the entries left out as deleted.
  if (complete && !entryLost) reply.write("]");
  reply.end();
  LOG_DBG("WEB", "Served file listing page for path: %s", currentPath.c_str());
}

void CrossPointWebServer::streamFileToClient(HalFile& file) const {
  NetworkClient client = server->client();
  static constexpr size_t CHUNK_SIZE = 4096;
  // Off the stack: the web-server task also runs TLS and SD from this stack.
  auto buffer = makeUniqueNoThrow<uint8_t[]>(CHUNK_SIZE);
  if (!buffer) {
    LOG_ERR("WEB", "OOM: %u byte stream buffer", (unsigned)CHUNK_SIZE);
    return;
  }

  bool ok = true;
  while (ok && file.available()) {
    const int result = file.read(buffer.get(), CHUNK_SIZE);
    if (result <= 0) break;
    const size_t bytesRead = static_cast<size_t>(result);
    size_t totalWritten = 0;
    while (totalWritten < bytesRead) {
      resetTaskWatchdogIfSubscribed();
      const size_t wrote = client.write(buffer.get() + totalWritten, bytesRead - totalWritten);
      if (wrote == 0) {
        // Nothing sent for about 10 s: the client stopped reading. Close it rather than leave the
        // socket to the next write.
        LOG_ERR("WEB", "Download stalled; closing the connection");
        client.stop();
        ok = false;
        break;
      }
      totalWritten += wrote;
    }
  }
  client.clear();
}

void CrossPointWebServer::handleDownload() const {
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (pathHasProtectedComponent(itemPath)) {
    server->send(403, "text/plain", "Cannot access system files");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (itemName.startsWith(".") || protectedpaths::isSensitivePath(itemPath.c_str())) {
    server->send(403, "text/plain", "Cannot access system files");
    return;
  }
  for (const auto* item : FsHelpers::HIDDEN_ITEMS) {
    if (itemName.equals(item)) {
      server->send(403, "text/plain", "Cannot access protected items");
      return;
    }
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  HalFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Path is a directory");
    return;
  }

  String contentType = "application/octet-stream";
  if (isEpubFile(itemPath)) {
    contentType = "application/epub+zip";
  }

  char nameBuf[128] = {0};
  String filename = "download";
  if (file.getName(nameBuf, sizeof(nameBuf))) {
    filename = nameBuf;
  }

  server->setContentLength(file.size());
  server->sendHeader("Content-Disposition", "attachment; filename=\"" + filename + "\"");
  server->send(200, contentType.c_str(), "");
  streamFileToClient(file);
  file.close();
}

// Diagnostic counters for upload performance analysis
static unsigned long uploadStartTime = 0;
static unsigned long totalWriteTime = 0;
static size_t writeCount = 0;
static size_t lastLoggedSize = 0;

static bool flushUploadBuffer(CrossPointWebServer::UploadState& state) {
  if (state.bufferPos > 0 && state.file && state.buffer) {
    resetTaskWatchdogIfSubscribed();  // Reset watchdog before potentially slow SD write
    const unsigned long writeStart = millis();
    const size_t written = state.file.write(state.buffer.get(), state.bufferPos);
    totalWriteTime += millis() - writeStart;
    writeCount++;
    resetTaskWatchdogIfSubscribed();  // Reset watchdog after SD write

    if (written != state.bufferPos) {
      LOG_DBG("WEB", "[UPLOAD] Buffer flush failed: expected %d, wrote %d", state.bufferPos, written);
      state.bufferPos = 0;
      return false;
    }
    state.bufferPos = 0;
  }
  return true;
}

static String uploadDestPath(const CrossPointWebServer::UploadState& state) {
  String filePath = state.path;
  if (!filePath.endsWith("/")) filePath += "/";
  filePath += state.fileName;
  return filePath;
}

// The path being written: the destination itself, or "<dest>.part" while overwriting.
static String uploadWritePath(const CrossPointWebServer::UploadState& state) {
  return state.staged ? uploadDestPath(state) + ".part" : uploadDestPath(state);
}

// Drop a partially written upload so a truncated book never lands in the library.
// An overwritten file is untouched: only its staged copy is removed.
static void removeUploadedFile(const CrossPointWebServer::UploadState& state) {
  Storage.remove(uploadWritePath(state).c_str());
}

static void appendUpload(CrossPointWebServer::UploadState& state, const uint8_t* data, const size_t length) {
  if (!state.file || !state.error.isEmpty()) return;

  // Buffer incoming data and flush when buffer is full
  // This reduces SD card write operations and improves throughput
  size_t remaining = length;
  while (remaining > 0) {
    const size_t space = CrossPointWebServer::UploadState::UPLOAD_BUFFER_SIZE - state.bufferPos;
    const size_t toCopy = (remaining < space) ? remaining : space;

    memcpy(state.buffer.get() + state.bufferPos, data, toCopy);
    state.bufferPos += toCopy;
    data += toCopy;
    remaining -= toCopy;

    // Flush buffer when full
    if (state.bufferPos >= CrossPointWebServer::UploadState::UPLOAD_BUFFER_SIZE) {
      if (!flushUploadBuffer(state)) {
        state.error = "Failed to write to SD card - disk may be full";
        state.file.close();
        state.buffer.reset();
        removeUploadedFile(state);
        return;
      }
    }
  }

  state.size += length;

  // Log progress every 100KB
  if (state.size - lastLoggedSize >= 102400) {
    const unsigned long elapsed = millis() - uploadStartTime;
    const float kbps = (elapsed > 0) ? (state.size / 1024.0) / (elapsed / 1000.0) : 0;
    LOG_DBG("WEB", "[UPLOAD] %d bytes (%.1f KB), %.1f KB/s, %d writes", state.size, state.size / 1024.0, kbps,
            writeCount);
    lastLoggedSize = state.size;
  }
}

// Replaces the existing file with its staged copy. Returns true if the staged copy must be kept:
// the original is gone and the copy could not be renamed.
static bool installStagedUpload(CrossPointWebServer::UploadState& state) {
  resetTaskWatchdogIfSubscribed();  // removing a large original walks its cluster chain
  const String dest = uploadDestPath(state);
  if (Storage.replaceFile(uploadWritePath(state).c_str(), dest.c_str())) return false;
  LOG_ERR("WEB", "[UPLOAD] Replace failed: %s", dest.c_str());
  // replaceFile removes the original before the rename: if it is gone,
  // the staged copy is the only one left, so keep it.
  const bool keepStaged = !Storage.exists(dest.c_str());
  state.error = keepStaged ? "Replace failed; the new file is kept as " + state.fileName + ".part"
                           : "Failed to replace the existing file";
  if (keepStaged) {
    // The original is gone: drop its cache and Library entry.
    clearBookCache(dest.c_str());
    if (library::isLibraryBookFile(dest.c_str())) library::markLibraryIndexDirty();
  }
  return keepStaged;
}

static void logUploadComplete(const CrossPointWebServer::UploadState& state) {
  const unsigned long elapsed = millis() - uploadStartTime;
  const float avgKbps = (elapsed > 0) ? (state.size / 1024.0) / (elapsed / 1000.0) : 0;
  const float writePercent = (elapsed > 0) ? (totalWriteTime * 100.0 / elapsed) : 0;
  LOG_DBG("WEB", "[UPLOAD] Complete: %s (%d bytes in %lu ms, avg %.1f KB/s)", state.fileName.c_str(), state.size,
          elapsed, avgKbps);
  LOG_DBG("WEB", "[UPLOAD] Diagnostics: %d writes, total write time: %lu ms (%.1f%%)", writeCount, totalWriteTime,
          writePercent);
}

// Writes out the buffer, closes the file and puts it in place. On failure state.error is set.
static void finishUpload(CrossPointWebServer::UploadState& state) {
  // Flush any remaining buffered data
  if (!flushUploadBuffer(state)) {
    state.error = "Failed to write final data to SD card";
  }
  // close() writes the final size: a failed close must not replace the original.
  if (!state.file.close() && state.error.isEmpty()) state.error = "Failed to write final data to SD card";
  const bool keepStaged = state.error.isEmpty() && state.staged && installStagedUpload(state);
  if (!state.error.isEmpty() && !keepStaged) removeUploadedFile(state);
  if (!state.error.isEmpty()) return;

  state.success = true;
  logUploadComplete(state);

  // Drop what was built from an older copy of the file; the reading position stays.
  const String filePath = uploadDestPath(state);
  clearBookContentCache(filePath.c_str());
  sleepImageChanged(filePath.c_str());
  if (library::isLibraryBookFile(filePath.c_str())) library::markLibraryIndexDirty();
}

static void abortUpload(CrossPointWebServer::UploadState& state) {
  state.bufferPos = 0;  // Discard buffered data
  state.buffer.reset();
  if (state.file) {
    state.file.close();
    removeUploadedFile(state);
  }
  state.error = "Upload aborted";
  LOG_DBG("WEB", "Upload aborted");
}

// Checks the name and destination, then opens the file. On refusal state.error is set.
void CrossPointWebServer::startUpload(UploadState& state) const {
  // Reset watchdog - this is the critical 1% crash point
  resetTaskWatchdogIfSubscribed();

  state.fileName = server->upload().filename;
  state.size = 0;
  state.success = false;
  state.error = "";
  state.staged = false;
  uploadStartTime = millis();
  lastLoggedSize = 0;
  state.bufferPos = 0;
  totalWriteTime = 0;
  writeCount = 0;
  state.buffer.reset();

  if (!FsHelpers::isSafePathComponent(state.fileName)) {
    state.error = "Invalid file name";
    LOG_DBG("WEB", "[UPLOAD] Rejected unsafe filename: %s", state.fileName.c_str());
    return;
  }

  // Get upload path from query parameter (defaults to root if not specified)
  // Note: We use query parameter instead of form data because multipart form
  // fields aren't available until after file upload completes
  if (server->hasArg("path")) {
    state.path = normalizeWebPath(server->arg("path"));
  } else {
    state.path = "/";
  }
  if (pathHasProtectedComponent(state.path)) {
    state.error = "Cannot write to system folders";
    LOG_DBG("WEB", "[UPLOAD] Rejected protected path: %s", state.path.c_str());
    return;
  }

  LOG_DBG("WEB", "[UPLOAD] START: %s to path: %s", state.fileName.c_str(), state.path.c_str());
  LOG_DBG("WEB", "[UPLOAD] Free heap: %d bytes", ESP.getFreeHeap());

  const String filePath = uploadDestPath(state);
  if (protectedpaths::isSensitivePath(filePath.c_str())) {
    state.error = "Cannot write protected items";
    return;
  }

  // Check if file already exists - SD operations can be slow
  resetTaskWatchdogIfSubscribed();
  if (Storage.exists(filePath.c_str())) {
    const String overwrite = server->arg("overwrite");
    if (overwrite != "1" && overwrite != "true") {
      state.error = "File already exists: " + state.fileName;
      LOG_DBG("WEB", "[UPLOAD] Collision: %s", filePath.c_str());
      return;
    }
    HalFile existing = Storage.open(filePath.c_str());
    if (existing && existing.isDirectory()) {
      state.error = "A folder with this name already exists: " + state.fileName;
      LOG_DBG("WEB", "[UPLOAD] Folder collision: %s", filePath.c_str());
      return;
    }
    existing.close();
    state.staged = true;
  }

  // The buffer spans upload callbacks; keep it off the task stack and release it at the end.
  state.buffer = makeUniqueNoThrow<uint8_t[]>(UploadState::UPLOAD_BUFFER_SIZE);
  if (!state.buffer) {
    state.error = tr(STR_MEMORY_ERROR);
    LOG_ERR("WEB", "OOM: upload buffer");
    return;
  }

  // Open file for writing - this can be slow due to FAT cluster allocation
  resetTaskWatchdogIfSubscribed();
  if (!Storage.openFileForWrite("WEB", uploadWritePath(state), state.file)) {
    state.error = "Failed to create file on SD card";
    LOG_DBG("WEB", "[UPLOAD] FAILED to create file: %s", uploadWritePath(state).c_str());
    state.buffer.reset();
    return;
  }
  resetTaskWatchdogIfSubscribed();

  LOG_DBG("WEB", "[UPLOAD] File created successfully: %s", uploadWritePath(state).c_str());
}

void CrossPointWebServer::handleUpload(UploadState& state) const {
  // Reset watchdog at start of every upload callback - HTTP parsing can be slow
  resetTaskWatchdogIfSubscribed();

  // Safety check: ensure server is still valid
  if (!running || !server) {
    LOG_DBG("WEB", "[UPLOAD] ERROR: handleUpload called but server not running!");
    return;
  }

  const HTTPUpload& upload = server->upload();

  if (upload.status == UPLOAD_FILE_START) {
    startUpload(state);
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (dropUploadIfCancelled()) return;
    appendUpload(state, upload.buf, upload.currentSize);
  } else if (upload.status == UPLOAD_FILE_END) {
    if (!server->client().connected()) return;
    if (state.file) finishUpload(state);
    state.buffer.reset();
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    abortUpload(state);
  }
}

void CrossPointWebServer::handleUploadPost(UploadState& state) const {
  if (state.success) {
    server->send(200, "text/plain", "File uploaded successfully: " + state.fileName);
  } else {
    const String error = state.error.isEmpty() ? "Unknown error during upload" : state.error;
    server->send(400, "text/plain", error);
  }
  // A later POST without a file part must not repeat this result.
  state.success = false;
  state.error = "";
}

void CrossPointWebServer::handleCreateFolder() const {
  // Get folder name from form data
  if (!server->hasArg("name")) {
    server->send(400, "text/plain", "Missing folder name");
    return;
  }

  const String folderName = server->arg("name");

  // Validate folder name
  if (folderName.isEmpty()) {
    server->send(400, "text/plain", "Folder name cannot be empty");
    return;
  }
  if (!FsHelpers::isSafePathComponent(folderName)) {
    LOG_DBG("WEB", "Rejected unsafe folder name: %s", folderName.c_str());
    server->send(400, "text/plain", "Invalid folder name");
    return;
  }
  if (isProtectedItemName(folderName)) {
    LOG_DBG("WEB", "Rejected protected folder name: %s", folderName.c_str());
    server->send(403, "text/plain", "Cannot create protected item");
    return;
  }

  // Get parent path
  String parentPath = "/";
  if (server->hasArg("path")) {
    parentPath = normalizeWebPath(server->arg("path"));
  }
  if (pathHasProtectedComponent(parentPath)) {
    server->send(403, "text/plain", "Cannot access system files");
    return;
  }

  // Build full folder path
  String folderPath = parentPath;
  if (!folderPath.endsWith("/")) folderPath += "/";
  folderPath += folderName;

  LOG_DBG("WEB", "Creating folder: %s", folderPath.c_str());

  // Check if already exists
  if (Storage.exists(folderPath.c_str())) {
    server->send(400, "text/plain", "Folder already exists");
    return;
  }

  // Create the folder
  if (Storage.mkdir(folderPath.c_str())) {
    LOG_DBG("WEB", "Folder created successfully: %s", folderPath.c_str());
    server->send(200, "text/plain", "Folder created: " + folderName);
  } else {
    LOG_DBG("WEB", "Failed to create folder: %s", folderPath.c_str());
    server->send(500, "text/plain", "Failed to create folder");
  }
}

void CrossPointWebServer::handleRename() const {
  if (!server->hasArg("path") || !server->hasArg("name")) {
    server->send(400, "text/plain", "Missing path or new name");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  String newName = server->arg("name");
  newName.trim();
  if (pathHasProtectedComponent(itemPath)) {
    server->send(403, "text/plain", "Cannot rename protected item");
    return;
  }

  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (newName.isEmpty()) {
    server->send(400, "text/plain", "New name cannot be empty");
    return;
  }
  // isSafePathComponent subsumes the separator check and also rejects "." and "..".
  // newName is a bare component that never goes through normalizeWebPath, so without
  // this a rename to ".." would escape the intended directory.
  if (!FsHelpers::isSafePathComponent(newName)) {
    server->send(400, "text/plain", "Invalid file name");
    return;
  }
  if (isProtectedItemName(newName)) {
    server->send(403, "text/plain", "Cannot rename to protected name");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (isProtectedItemName(itemName)) {
    server->send(403, "text/plain", "Cannot rename protected item");
    return;
  }
  if (newName == itemName) {
    server->send(200, "text/plain", "Name unchanged");
    return;
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  HalFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  file.close();

  String parentPath = itemPath.substring(0, itemPath.lastIndexOf('/'));
  if (parentPath.isEmpty()) {
    parentPath = "/";
  }
  String newPath = parentPath;
  if (!newPath.endsWith("/")) {
    newPath += "/";
  }
  newPath += newName;
  // The folder a store lives in counts too: relocated, the store would sit under a path the
  // check no longer matches.
  if (protectedpaths::isSensitiveOrHoldsOne(itemPath.c_str()) ||
      protectedpaths::isSensitiveOrHoldsOne(newPath.c_str())) {
    file.close();
    server->send(403, "text/plain", "Cannot move protected item");
    return;
  }

  if (Storage.exists(newPath.c_str())) {
    server->send(409, "text/plain", "Target already exists");
    return;
  }

  // renamePathWithState(), not rename()+clearBookCache(): this handler used to DELETE the book's
  // cache and leave its bookmarks behind, so renaming from the web threw away the progress the
  // on-device rename carefully carries over. Same helper as the file browser now, folders
  // included -- it moves the state of every book inside one, and puts it all back if any part
  // fails.
  const bool success = renamestate::renamePathWithState(itemPath.c_str(), newPath.c_str(), "WEB");

  if (success) {
    sleepImageChanged(newPath.c_str());
    LOG_DBG("WEB", "Renamed file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(200, "text/plain", "Renamed successfully");
  } else {
    LOG_ERR("WEB", "Failed to rename file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(500, "text/plain", "Failed to rename file");
  }
}

void CrossPointWebServer::handleMove() const {
  if (!server->hasArg("path") || !server->hasArg("dest")) {
    server->send(400, "text/plain", "Missing path or destination");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  String destPath = normalizeWebPath(server->arg("dest"));

  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (destPath.isEmpty()) {
    server->send(400, "text/plain", "Invalid destination");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (pathHasProtectedComponent(itemPath) || pathHasProtectedComponent(destPath)) {
    server->send(403, "text/plain", "Cannot move protected item");
    return;
  }
  if (destPath != "/") {
    const String destName = destPath.substring(destPath.lastIndexOf('/') + 1);
    if (isProtectedItemName(destName)) {
      server->send(403, "text/plain", "Cannot move into protected folder");
      return;
    }
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  HalFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Only files can be moved");
    return;
  }

  if (!Storage.exists(destPath.c_str())) {
    file.close();
    server->send(404, "text/plain", "Destination not found");
    return;
  }
  HalFile destDir = Storage.open(destPath.c_str());
  if (!destDir || !destDir.isDirectory()) {
    if (destDir) {
      destDir.close();
    }
    file.close();
    server->send(400, "text/plain", "Destination is not a folder");
    return;
  }
  destDir.close();

  String newPath = destPath;
  if (!newPath.endsWith("/")) {
    newPath += "/";
  }
  newPath += itemName;
  // The folder a store lives in counts too: relocated, the store would sit under a path the
  // check no longer matches.
  if (protectedpaths::isSensitiveOrHoldsOne(itemPath.c_str()) ||
      protectedpaths::isSensitiveOrHoldsOne(newPath.c_str())) {
    file.close();
    server->send(403, "text/plain", "Cannot move protected item");
    return;
  }

  if (newPath == itemPath) {
    file.close();
    server->send(200, "text/plain", "Already in destination");
    return;
  }
  if (Storage.exists(newPath.c_str())) {
    file.close();
    server->send(409, "text/plain", "Target already exists");
    return;
  }

  clearBookCache(itemPath.c_str());
  file.close();
  const bool success = ClippingStore::moveBook(itemPath.c_str(), newPath.c_str());

  if (success) {
    bookinsights::followMove(itemPath.c_str(), newPath.c_str());
    sleepImageChanged(newPath.c_str());
    LOG_DBG("WEB", "Moved file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(200, "text/plain", "Moved successfully");
  } else {
    LOG_ERR("WEB", "Failed to move file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(500, "text/plain", "Failed to move file");
  }
}

void CrossPointWebServer::handleDelete() const {
  // To ensure backwards compatibility, plain `path` is mapped
  // to a single element JSON array.
  bool hasPathArg = server->hasArg("path");
  bool hasPathsArg = server->hasArg("paths");
  // Check 'paths' or `path` argument is provided
  if (!(hasPathArg || hasPathsArg)) {
    server->send(400, "text/plain", "Missing `path` or `paths` argument");
    return;
  }
  if (hasPathArg && hasPathsArg) {
    server->send(400, "text/plain", "Provide either 'path' or 'paths', not both");
    return;
  }

  // Parse paths
  String pathsArg;
  JsonDocument doc;
  DeserializationError error = DeserializationError(DeserializationError::Code::Ok);
  if (hasPathsArg) {
    pathsArg = server->arg("paths");
    error = deserializeJson(doc, pathsArg);
  } else {
    pathsArg = server->arg("path");
    doc.add(pathsArg);
  }
  if (error) {
    server->send(400, "text/plain", "Invalid paths format");
    return;
  }

  auto paths = doc.as<JsonArray>();
  if (paths.isNull() || paths.size() == 0) {
    server->send(400, "text/plain", "No paths provided");
    return;
  }

  // Iterate over paths and delete each item
  bool allSuccess = true;
  String failedItems;

  for (const auto& p : paths) {
    auto itemPath = normalizeWebPath(p.as<String>());

    // Validate path
    if (itemPath.isEmpty() || itemPath == "/") {
      failedItems += itemPath + " (cannot delete root); ";
      allSuccess = false;
      continue;
    }

    // Credential stores stay on the device whatever the listing shows, and so does the folder
    // they live in: deleting it would take them along.
    if (protectedpaths::isSensitiveOrHoldsOne(itemPath.c_str())) {
      failedItems += itemPath + " (protected file); ";
      allSuccess = false;
      continue;
    }

    // normalizeWebPath() above already guarantees the leading slash.
    //
    // Anything else the listing shows can be deleted -- vetoing every dot entry is
    // what stranded the folders macOS leaves behind (.Spotlight-V100,
    // .Trashes). Only the filesystem's own bookkeeping is still refused, and it
    // never lists in the first place; /delete is a public endpoint, so the
    // check stays here rather than resting on the UI not offering it.
    if (pathHasProtectedComponent(itemPath)) {
      failedItems += itemPath + " (protected file); ";
      allSuccess = false;
      continue;
    }

    // Check if item exists
    if (!Storage.exists(itemPath.c_str())) {
      failedItems += itemPath + " (not found); ";
      allSuccess = false;
      continue;
    }

    // Folders are removed with their contents, the same walk the on-device
    // browser uses -- it clears each book's reading cache as it goes.
    const bool success = deletePathRecursive(std::string(itemPath.c_str()));

    if (!success) {
      failedItems += itemPath + " (deletion failed); ";
      allSuccess = false;
    }
  }

  if (allSuccess) {
    server->send(200, "text/plain", "All items deleted successfully");
  } else {
    server->send(500, "text/plain", "Failed to delete some items: " + failedItems);
  }
}

namespace {
// "YYYY-MM-DD" for a day counted from 1970-01-01 (Howard Hinnant's civil_from_days).
void civilDate(const int32_t z0, char out[11]) {
  const int32_t z = z0 + 719468;
  const int32_t era = (z >= 0 ? z : z - 146096) / 146097;
  const auto doe = static_cast<uint32_t>(z - era * 146097);
  const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint32_t mp = (5 * doy + 2) / 153;
  const uint32_t d = doy - (153 * mp + 2) / 5 + 1;
  const uint32_t m = mp < 10 ? mp + 3 : mp - 9;
  const int32_t y = static_cast<int32_t>(yoe) + era * 400 + (m <= 2 ? 1 : 0);
  snprintf(out, 11, "%04ld-%02lu-%02lu", static_cast<long>(y), static_cast<unsigned long>(m),
           static_cast<unsigned long>(d));
}
// Days from 1970-01-01 to 2000-01-01: the sync markers count from 2000.
constexpr int32_t DAYS_1970_TO_2000 = 10957;
}  // namespace

void CrossPointWebServer::handleInsightsPage() const {
  sendStaticContent(server.get(), InsightsPageHtml, sizeof(InsightsPageHtml), InsightsPageHtmlETag, "text/html");
}

// The books with recorded time, and the last day the sync server has (days up to it cannot change).
void CrossPointWebServer::handleGetStatsBooks() const {
  ReadingStatsStore::Loaded stats;
  if (!stats.loaded()) {
    server->send(503, "text/plain", "Reading stats unavailable");
    return;
  }
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  ChunkedReply reply(*server);
  JsonDocument doc;
  const int32_t locked = statsEditor::lockedThroughDay();
  char date[11];
  reply.write("{\"lockedThrough\":");
  if (locked > 0) {
    civilDate(locked + DAYS_1970_TO_2000, date);
    reply.write("\"");
    reply.write(date);
    reply.write("\"");
  } else {
    reply.write("null");
  }
  reply.write(",\"books\":[");
  bool first = true;
  for (const auto& b : READING_STATS_STORE.getBooks()) {
    doc.clear();
    doc["path"] = b.path;
    doc["language"] = b.language;
    doc["minutes"] = b.minutesRead;
    doc["finished"] = READING_STATS_STORE.isFinished(b.path);
    // lastReadDay counts from the store's own epoch, not 1970.
    civilDate(b.lastReadDay - ReadingStatsStore::dayNumber(1970, 1, 1), date);
    doc["lastRead"] = date;
    if (!first) reply.write(",");
    first = false;
    serializeJson(doc, reply);
  }
  reply.write("]}");
  reply.end();
}

// One book's reading days.
void CrossPointWebServer::handleGetStatsBook() const {
  const String path = server->arg("path");
  BookStats book;
  if (path.isEmpty() || !book.load(path.c_str())) {
    server->send(404, "text/plain", "No stats for this book");
    return;
  }
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  ChunkedReply reply(*server);
  char line[64];
  snprintf(line, sizeof(line), "{\"sessions\":%lu,\"days\":[", static_cast<unsigned long>(book.getSessions()));
  reply.write(line);
  bool first = true;
  for (const auto& d : book.getDays()) {
    snprintf(line, sizeof(line), "%s{\"date\":\"%04u-%02u-%02u\",\"minutes\":%u}", first ? "" : ",", d.year, d.month,
             d.day, d.minutes);
    reply.write(line);
    first = false;
  }
  reply.write("]}");
  reply.end();
}

// {"path", "date": "YYYY-MM-DD", "minutes"}: sets one book's minutes on one day.
void CrossPointWebServer::handlePostStatsDay() const {
  JsonDocument doc;
  if (!server->hasArg("plain") || deserializeJson(doc, server->arg("plain"))) {
    server->send(400, "text/plain", "Invalid JSON");
    return;
  }
  const char* path = doc["path"] | "";
  const char* date = doc["date"] | "";
  const int minutes = doc["minutes"] | -1;
  unsigned y = 0, m = 0, d = 0;
  if (!*path || sscanf(date, "%4u-%2u-%2u", &y, &m, &d) != 3 || minutes < 0 || minutes > 1440) {
    server->send(400, "text/plain", "Need path, date and 0-1440 minutes");
    return;
  }
  switch (statsEditor::setBookDay(path, static_cast<uint16_t>(y), static_cast<uint8_t>(m), static_cast<uint8_t>(d),
                                  static_cast<uint16_t>(minutes))) {
    case statsEditor::Result::Ok:
      server->send(200, "text/plain", "OK");
      return;
    case statsEditor::Result::Locked:
      server->send(409, "text/plain", "That day is already synced");
      return;
    case statsEditor::Result::BadDate:
      server->send(400, "text/plain", "Invalid date");
      return;
    case statsEditor::Result::Failed:
      server->send(500, "text/plain", "Could not save");
      return;
  }
}

void CrossPointWebServer::handleSettingsPage() const {
  sendStaticContent(server.get(), SettingsPageHtml, sizeof(SettingsPageHtml), SettingsPageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served settings page");
}

void CrossPointWebServer::handleGetSettings() const {
  // Pass the SD font registry so the fontFamily setting's enumStringValues
  // includes SD-resident families — otherwise the web API only exposes the
  // three built-in fonts.
  std::vector<DictionaryEntry> dictionaries;
  DictionaryRegistry::discover(dictionaries);
  // ?keys=a,b returns only those settings, so a plugin need not read the whole list.
  const String keys = server->arg("keys");
  const auto wants = [&keys](const char* key) { return key && (keys.isEmpty() || listContainsKey(keys, key)); };

  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  ChunkedReply reply(*server);
  reply.write("[");

  bool seenFirst = false;
  JsonDocument doc;

  // One entry at a time: building the whole list first can exhaust the heap
  // right after a plugin relay.
  forEachSetting(&sdFontSystem.registry(), &dictionaries, wants, [&](const SettingInfo& s) {
    if (s.webHidden) return;

    doc.clear();
    doc["key"] = s.key;
    doc["name"] = I18N.get(s.nameId);
    // No category: persisted and readable by plugins, but not a row on the settings page.
    if (s.category != StrId::STR_NONE_OPT) doc["category"] = I18N.get(s.category);

    switch (s.type) {
      case SettingType::TOGGLE: {
        doc["type"] = "toggle";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        }
        break;
      }
      case SettingType::ENUM: {
        // The wire protocol is the OPTION INDEX, so a row with a custom menu order must send
        // both its options and its value in that order -- see SettingInfo::enumOrder.
        const auto labels = s.orderedEnumLabels();
        const bool toggle = s.enumStringValues.empty() && labels.size() == 2 && labels[0] == StrId::STR_STATE_OFF &&
                            labels[1] == StrId::STR_STATE_ON;
        doc["type"] = toggle ? "toggle" : "enum";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(s.slotFromStored(SETTINGS.*(s.valuePtr)));
        } else if (s.valueGetter) {
          doc["value"] = static_cast<int>(s.slotFromStored(s.valueGetter()));
        }
        if (toggle) break;
        JsonArray options = doc["options"].to<JsonArray>();
        if (!s.enumStringValues.empty()) {
          for (const auto& opt : s.enumStringValues) {
            options.add(opt);
          }
        } else {
          for (const auto& opt : s.orderedEnumLabels()) {
            options.add(I18N.get(opt));
          }
        }
        break;
      }
      case SettingType::VALUE: {
        doc["type"] = "value";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        }
        doc["min"] = s.valueRange.min;
        doc["max"] = s.valueRange.max;
        doc["step"] = s.valueRange.step;
        break;
      }
      case SettingType::STRING: {
        doc["type"] = "string";
        if (s.obfuscated) {
          // Device-bound credentials may contain invalid text after an SD card move.
          doc["value"] = nullptr;
          doc["hasPassword"] =
              s.stringGetter
                  ? !s.stringGetter().empty()
                  : s.stringMaxLen > 0 && *(reinterpret_cast<const char*>(&SETTINGS) + s.stringOffset) != '\0';
        } else if (s.stringGetter) {
          doc["value"] = s.stringGetter();
        } else if (s.stringMaxLen > 0) {
          doc["value"] = reinterpret_cast<const char*>(&SETTINGS) + s.stringOffset;
        }
        break;
      }
      default:
        return;
    }

    // A truncated options list would shift option indexes, so skip the entry instead.
    if (doc.overflowed()) {
      LOG_ERR("WEB", "OOM: setting JSON for %s", s.key);
      return;
    }
    if (seenFirst) reply.write(',');
    seenFirst = true;
    serializeJson(doc, reply);
    yield();                          // Yield to allow WiFi and other tasks to process during a slow send
    resetTaskWatchdogIfSubscribed();  // Reset watchdog: writing a full chunk blocks on the network
  });

  reply.write("]");
  reply.end();
  LOG_DBG("WEB", "Served settings API");
}

void CrossPointWebServer::handlePostSettings() {
  if (!server->hasArg("plain")) {
    server->send(400, "text/plain", "Missing JSON body");
    return;
  }

  const String body = server->arg("plain");
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body);
  if (err) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return;
  }

  std::vector<DictionaryEntry> dictionaries;
  DictionaryRegistry::discover(dictionaries);
  const auto& settings = getSettingsList(&sdFontSystem.registry(), &dictionaries);

  // Checked before any setting changes: the copy into a fixed buffer would silently cut a
  // long value, or one with an embedded NUL.
  for (const auto& s : settings) {
    if (!s.key || s.webHidden || s.type != SettingType::STRING || s.stringSetter || s.stringMaxLen == 0) continue;
    if (!doc[s.key].is<const char*>()) continue;
    const std::string val = doc[s.key].as<std::string>();
    if (val.size() >= s.stringMaxLen || val.find('\0') != std::string::npos) {
      server->send(400, "text/plain",
                   String(I18N.get(s.nameId)) + ": at most " + String(s.stringMaxLen - 1) + " bytes, no NUL");
      return;
    }
  }

  int applied = 0;
  for (const auto& s : settings) {
    if (!s.key || s.webHidden) continue;
    if (!doc[s.key].is<JsonVariant>()) continue;

    switch (s.type) {
      case SettingType::TOGGLE: {
        const int val = doc[s.key].as<int>() ? 1 : 0;
        if (s.valuePtr) {
          SETTINGS.*(s.valuePtr) = val;
        }
        applied++;
        break;
      }
      case SettingType::ENUM: {
        const int val = doc[s.key].as<int>();
        const int maxVal = s.enumStringValues.empty() ? static_cast<int>(s.enumLabels().size())
                                                      : static_cast<int>(s.enumStringValues.size());
        if (val >= 0 && val < maxVal) {
          const uint8_t stored = s.storedFromSlot(static_cast<uint8_t>(val));
          if (s.valuePtr) {
            SETTINGS.*(s.valuePtr) = stored;
          } else if (s.valueSetter) {
            s.valueSetter(stored);
          }
          applied++;
        }
        break;
      }
      case SettingType::VALUE: {
        const int val = doc[s.key].as<int>();
        if (val >= s.valueRange.min && val <= s.valueRange.max) {
          if (s.valuePtr) {
            SETTINGS.*(s.valuePtr) = static_cast<uint8_t>(val);
          }
          applied++;
        }
        break;
      }
      case SettingType::STRING: {
        const std::string val = doc[s.key].as<std::string>();
        if (s.stringSetter) {
          s.stringSetter(val);
        } else if (s.stringMaxLen > 0) {
          char* ptr = reinterpret_cast<char*>(&SETTINGS) + s.stringOffset;
          strncpy(ptr, val.c_str(), s.stringMaxLen - 1);
          ptr[s.stringMaxLen - 1] = '\0';
        }
        applied++;
        break;
      }
      default:
        break;
    }
  }

  SETTINGS.saveToFile();

  LOG_DBG("WEB", "Applied %d setting(s)", applied);
  server->send(200, "text/plain", String("Applied ") + String(applied) + " setting(s)");
}

// ---- OPDS Server API ----

void CrossPointWebServer::handleGetOpdsServers() const {
  const auto& servers = OPDS_STORE.getServers();

  // Stream JSON array incrementally to avoid allocating the full response in memory
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent("[");

  char output[512];
  constexpr size_t outputSize = sizeof(output);
  JsonDocument doc;
  bool seenFirst = false;  // an oversize entry is skipped, so the index cannot place the commas

  for (size_t i = 0; i < servers.size(); i++) {
    doc.clear();
    doc["index"] = i;
    doc["name"] = servers[i].name;
    doc["url"] = servers[i].url;
    doc["username"] = servers[i].username;
    // Never expose passwords over the API — only indicate whether one is set
    doc["hasPassword"] = !servers[i].password.empty();
    // Header values may hold secrets (e.g. an auth proxy token) — same treatment as passwords
    JsonArray headersArr = doc["headers"].to<JsonArray>();
    for (const auto& header : servers[i].customHeaders) {
      JsonObject h = headersArr.add<JsonObject>();
      h["name"] = header.name;
      h["hasValue"] = !header.value.empty();
    }

    const size_t written = serializeJson(doc, output, outputSize);
    if (written >= outputSize) continue;

    if (seenFirst) server->sendContent(",");
    seenFirst = true;
    server->sendContent(output);
    yield();                          // Yield to allow WiFi and other tasks to process during a slow send
    resetTaskWatchdogIfSubscribed();  // Reset watchdog: each sendContent() is a blocking network write
  }

  server->sendContent("]");
  server->sendContent("");
  LOG_DBG("WEB", "Served OPDS servers API (%zu servers)", servers.size());
}

void CrossPointWebServer::handlePostOpdsServer() {
  if (!server->hasArg("plain")) {
    server->send(400, "text/plain", "Missing JSON body");
    return;
  }

  const String body = server->arg("plain");
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body);
  if (err) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return;
  }

  OpdsServer opdsServer;
  opdsServer.name = doc["name"] | std::string("");
  opdsServer.url = doc["url"] | std::string("");
  opdsServer.username = doc["username"] | std::string("");

  // The password field is optional in the JSON payload. When absent (vs. present but empty),
  // we preserve the existing password — the web UI omits it when the user hasn't changed it.
  bool hasPasswordField = doc["password"].is<const char*>() || doc["password"].is<std::string>();
  std::string password = doc["password"] | std::string("");

  // Custom headers: the "headers" array is optional and, when present, is expected to have
  // one entry per slot. Each entry's "value" key is optional the same way "password" is above
  // — absent means preserve that slot's existing value on update.
  bool hasHeadersField = doc["headers"].is<JsonArrayConst>();
  std::array<std::string, OpdsServer::MAX_CUSTOM_HEADERS> headerNames;
  std::array<bool, OpdsServer::MAX_CUSTOM_HEADERS> headerValueProvided{};
  std::array<std::string, OpdsServer::MAX_CUSTOM_HEADERS> headerValues;
  if (hasHeadersField) {
    size_t i = 0;
    for (JsonObjectConst h : doc["headers"].as<JsonArrayConst>()) {
      if (i >= OpdsServer::MAX_CUSTOM_HEADERS) break;
      headerNames[i] = h["name"] | std::string("");
      headerValueProvided[i] = h["value"].is<const char*>() || h["value"].is<std::string>();
      headerValues[i] = h["value"] | std::string("");
      i++;
    }
  }

  if (doc["index"].is<int>()) {
    int idx = doc["index"].as<int>();
    if (idx < 0 || idx >= static_cast<int>(OPDS_STORE.getCount())) {
      server->send(400, "text/plain", "Invalid server index");
      return;
    }
    const auto* existing = OPDS_STORE.getServer(static_cast<size_t>(idx));
    // Preserve existing password if not explicitly provided
    if (!hasPasswordField && existing) password = existing->password;
    opdsServer.password = password;

    for (size_t i = 0; i < OpdsServer::MAX_CUSTOM_HEADERS; i++) {
      if (hasHeadersField) {
        opdsServer.customHeaders[i].name = headerNames[i];
        if (headerNames[i].empty()) {
          // An empty name clears the slot outright — never leave a stale value
          // paired with no name, even if the payload omitted "value".
          opdsServer.customHeaders[i].value.clear();
        } else {
          opdsServer.customHeaders[i].value =
              headerValueProvided[i] ? headerValues[i] : (existing ? existing->customHeaders[i].value : std::string());
        }
      } else if (existing) {
        opdsServer.customHeaders[i] = existing->customHeaders[i];
      }
    }

    OPDS_STORE.updateServer(static_cast<size_t>(idx), opdsServer);
    LOG_DBG("WEB", "Updated OPDS server at index %d", idx);
  } else {
    opdsServer.password = password;

    if (hasHeadersField) {
      for (size_t i = 0; i < OpdsServer::MAX_CUSTOM_HEADERS; i++) {
        opdsServer.customHeaders[i].name = headerNames[i];
        opdsServer.customHeaders[i].value = headerValues[i];
      }
    }

    if (!OPDS_STORE.addServer(opdsServer)) {
      server->send(400, "text/plain", "Cannot add server (limit reached)");
      return;
    }
    LOG_DBG("WEB", "Added new OPDS server: %s", opdsServer.name.c_str());
  }

  server->send(200, "text/plain", "OK");
}

// Uses POST (not HTTP DELETE) because ESP32 WebServer doesn't support DELETE with body.
void CrossPointWebServer::handleDeleteOpdsServer() {
  if (!server->hasArg("plain")) {
    server->send(400, "text/plain", "Missing JSON body");
    return;
  }

  const String body = server->arg("plain");
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body);
  if (err) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return;
  }

  if (!doc["index"].is<int>()) {
    server->send(400, "text/plain", "Missing index");
    return;
  }

  int idx = doc["index"].as<int>();
  if (idx < 0 || idx >= static_cast<int>(OPDS_STORE.getCount())) {
    server->send(400, "text/plain", "Invalid server index");
    return;
  }

  OPDS_STORE.removeServer(static_cast<size_t>(idx));
  LOG_DBG("WEB", "Deleted OPDS server at index %d", idx);
  server->send(200, "text/plain", "OK");
}

// ---- Wi-Fi Credentials API ----

void CrossPointWebServer::handleGetWifiNetworks() const {
  const auto credentials = WIFI_STORE.getCredentialSummaries();

  // Stream JSON array incrementally to avoid allocating the full response in memory
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent("[");

  char output[320];
  constexpr size_t outputSize = sizeof(output);
  JsonDocument doc;
  bool seenFirst = false;

  for (size_t i = 0; i < credentials.size(); i++) {
    doc.clear();
    doc["index"] = i;
    doc["ssid"] = credentials[i].ssid;
    // Never expose Wi-Fi passwords over the API — only indicate whether one is set
    doc["hasPassword"] = credentials[i].hasPassword;
    doc["isLastConnected"] = credentials[i].isLastConnected;

    const size_t written = serializeJson(doc, output, outputSize);
    if (written >= outputSize) continue;

    if (seenFirst) server->sendContent(",");
    seenFirst = true;
    server->sendContent(output);
    yield();                          // Yield to allow WiFi and other tasks to process during a slow send
    resetTaskWatchdogIfSubscribed();  // Reset watchdog: each sendContent() is a blocking network write
  }

  server->sendContent("]");
  server->sendContent("");
  LOG_DBG("WEB", "Served Wi-Fi credentials API (%zu network(s))", credentials.size());
}

void CrossPointWebServer::handlePostWifiNetwork() {
  if (!server->hasArg("plain")) {
    server->send(400, "text/plain", "Missing JSON body");
    return;
  }

  const String body = server->arg("plain");
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body);
  if (err) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return;
  }

  std::string ssid = doc["ssid"] | std::string("");
  if (ssid.empty()) {
    server->send(400, "text/plain", "SSID is required");
    return;
  }

  // The password field is optional in the JSON payload. When absent (vs. present but empty),
  // preserve the existing password for updates. Empty passwords are valid for open networks.
  bool hasPasswordField = doc["password"].is<const char*>() || doc["password"].is<std::string>();
  std::string password = doc["password"] | std::string("");

  if (doc["index"].is<int>()) {
    int idx = doc["index"].as<int>();
    if (idx < 0) {
      server->send(400, "text/plain", "Invalid network index");
      return;
    }
    const auto credential = WIFI_STORE.getCredentialAt(static_cast<size_t>(idx));
    if (!credential) {
      server->send(400, "text/plain", "Invalid network index");
      return;
    }

    const std::string oldSsid = credential->ssid;
    if (!hasPasswordField) {
      password = credential->password;
    }

    bool ok = true;
    if (oldSsid != ssid) {
      ok = WIFI_STORE.removeCredential(oldSsid) && WIFI_STORE.addCredential(ssid, password);
    } else {
      ok = WIFI_STORE.addCredential(ssid, password);
    }

    if (!ok) {
      server->send(400, "text/plain", "Failed to update Wi-Fi network");
      return;
    }

    LOG_DBG("WEB", "Updated Wi-Fi network at index %d (SSID: %s)", idx, ssid.c_str());
  } else {
    if (!WIFI_STORE.addCredential(ssid, password)) {
      server->send(400, "text/plain", "Cannot add network (limit reached)");
      return;
    }
    LOG_DBG("WEB", "Added Wi-Fi network: %s", ssid.c_str());
  }

  server->send(200, "text/plain", "OK");
}

// Uses POST (not HTTP DELETE) because ESP32 WebServer doesn't support DELETE with body.
void CrossPointWebServer::handleDeleteWifiNetwork() {
  if (!server->hasArg("plain")) {
    server->send(400, "text/plain", "Missing JSON body");
    return;
  }

  const String body = server->arg("plain");
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body);
  if (err) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return;
  }

  if (!doc["index"].is<int>()) {
    server->send(400, "text/plain", "Missing index");
    return;
  }

  int idx = doc["index"].as<int>();
  if (idx < 0) {
    server->send(400, "text/plain", "Invalid network index");
    return;
  }
  const auto ssid = WIFI_STORE.getSsidAt(static_cast<size_t>(idx));
  if (!ssid) {
    server->send(400, "text/plain", "Invalid network index");
    return;
  }

  if (!WIFI_STORE.removeCredential(*ssid)) {
    server->send(400, "text/plain", "Failed to delete Wi-Fi network");
    return;
  }

  LOG_DBG("WEB", "Deleted Wi-Fi network at index %d (SSID: %s)", idx, ssid->c_str());
  server->send(200, "text/plain", "OK");
}

// WebSocket callback trampoline
void CrossPointWebServer::wsEventCallback(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (wsInstance) {
    wsInstance->onWebSocketEvent(num, type, payload, length);
  }
}

// Decimal digits with an optional leading '+'.
static bool isUploadSize(const String& token) {
  const unsigned digitStart = token.startsWith("+") ? 1 : 0;
  if (token.length() <= digitStart) return false;
  for (unsigned i = digitStart; i < token.length(); i++) {
    if (!isdigit((unsigned char)token[i])) return false;
  }
  return true;
}

// "START:<filename>:<size>:<path>": checks the target and opens the file.
void CrossPointWebServer::startWsUpload(const uint8_t num, const String& msg) {
  // Reject any START while an upload is already active to prevent
  // leaking the open wsUploadFile handle (owning client re-START included)
  if (wsUploadInProgress) {
    wsServer->sendTXT(num, "ERROR:Upload already in progress");
    return;
  }

  // Parse: START:<filename>:<size>:<path>
  int firstColon = msg.indexOf(':', 6);
  int secondColon = msg.indexOf(':', firstColon + 1);
  if (firstColon <= 0 || secondColon <= 0) {
    wsServer->sendTXT(num, "ERROR:Invalid START format");
    return;
  }

  wsUploadFileName = msg.substring(6, firstColon);
  if (!FsHelpers::isSafePathComponent(wsUploadFileName)) {
    LOG_DBG("WS", "START rejected: invalid filename '%s'", wsUploadFileName.c_str());
    wsServer->sendTXT(num, "ERROR:Invalid file name");
    return;
  }
  String sizeToken = msg.substring(firstColon + 1, secondColon);
  if (!isUploadSize(sizeToken)) {
    LOG_DBG("WS", "START rejected: invalid size token '%s'", sizeToken.c_str());
    wsServer->sendTXT(num, "ERROR:Invalid START format");
    return;
  }
  wsUploadSize = sizeToken.toInt();
  wsUploadPath = normalizeWebPath(msg.substring(secondColon + 1));
  if (pathHasProtectedComponent(wsUploadPath)) {
    LOG_DBG("WS", "START rejected: protected path '%s'", wsUploadPath.c_str());
    wsServer->sendTXT(num, "ERROR:Cannot write to system folders");
    return;
  }
  wsUploadReceived = 0;
  wsLastProgressSent = 0;
  wsUploadStartTime = millis();

  const String filePath = wsUploadFilePath();
  if (protectedpaths::isSensitivePath(filePath.c_str())) {
    wsServer->sendTXT(num, "ERROR:Cannot write protected items");
    return;
  }

  resetTaskWatchdogIfSubscribed();
  if (Storage.exists(filePath.c_str())) {
    LOG_DBG("WS", "Upload collision: %s", filePath.c_str());
    wsServer->sendTXT(num, "ERROR:File already exists: " + wsUploadFileName);
    return;
  }

  LOG_DBG("WS", "Starting upload: %s (%d bytes) to %s", wsUploadFileName.c_str(), wsUploadSize, filePath.c_str());

  // Open file for writing
  resetTaskWatchdogIfSubscribed();
  if (!Storage.openFileForWrite("WS", filePath, wsUploadFile)) {
    wsServer->sendTXT(num, "ERROR:Failed to create file");
    wsUploadInProgress = false;
    wsUploadClientNum = 255;
    return;
  }
  resetTaskWatchdogIfSubscribed();

  // Zero-byte upload: complete immediately without waiting for BIN frames
  if (wsUploadSize == 0) {
    // Explicit close() required: file-scope global persists beyond function scope
    wsUploadFile.close();
    wsLastCompleteName = wsUploadFileName;
    wsLastCompleteSize = 0;
    wsLastCompleteAt = millis();
    LOG_DBG("WS", "Zero-byte upload complete: %s", filePath.c_str());
    clearBookContentCache(filePath.c_str());
    sleepImageChanged(filePath.c_str());
    if (library::isLibraryBookFile(filePath.c_str())) library::markLibraryIndexDirty();
    wsServer->sendTXT(num, "DONE");
    wsLastProgressSent = 0;
    return;
  }

  wsUploadClientNum = num;
  wsUploadInProgress = true;
  wsServer->sendTXT(num, "READY");
}

void CrossPointWebServer::finishWsUpload(const uint8_t num) {
  // Explicit close() required: file-scope global persists beyond function scope
  wsUploadFile.close();
  wsUploadInProgress = false;
  wsUploadClientNum = 255;

  wsLastCompleteName = wsUploadFileName;
  wsLastCompleteSize = wsUploadSize;
  wsLastCompleteAt = millis();

  unsigned long elapsed = millis() - wsUploadStartTime;
  float kbps = (elapsed > 0) ? (wsUploadSize / 1024.0) / (elapsed / 1000.0) : 0;

  LOG_DBG("WS", "Upload complete: %s (%d bytes in %lu ms, %.1f KB/s)", wsUploadFileName.c_str(), wsUploadSize, elapsed,
          kbps);

  // Drop what was built from an older copy of the file; the reading position stays.
  const String filePath = wsUploadFilePath();
  clearBookContentCache(filePath.c_str());
  sleepImageChanged(filePath.c_str());
  if (library::isLibraryBookFile(filePath.c_str())) library::markLibraryIndexDirty();

  wsServer->sendTXT(num, "DONE");
  wsLastProgressSent = 0;
}

// One binary frame of file data.
void CrossPointWebServer::receiveWsUpload(const uint8_t num, const uint8_t* payload, const size_t length) {
  if (!wsUploadInProgress || !wsUploadFile || num != wsUploadClientNum) {
    wsServer->sendTXT(num, "ERROR:No upload in progress");
    return;
  }

  // Write binary data directly to file
  size_t remaining = wsUploadSize - wsUploadReceived;
  if (length > remaining) {
    abortWsUpload("WS");
    wsServer->sendTXT(num, "ERROR:Upload overflow");
    return;
  }
  resetTaskWatchdogIfSubscribed();
  size_t written = wsUploadFile.write(payload, length);
  resetTaskWatchdogIfSubscribed();

  if (written != length) {
    abortWsUpload("WS");
    wsServer->sendTXT(num, "ERROR:Write failed - disk full?");
    return;
  }

  wsUploadReceived += written;

  // Send progress update (every 64KB or at end)
  if (wsUploadReceived - wsLastProgressSent >= 65536 || wsUploadReceived >= wsUploadSize) {
    String progress = "PROGRESS:" + String(wsUploadReceived) + ":" + String(wsUploadSize);
    wsServer->sendTXT(num, progress);
    wsLastProgressSent = wsUploadReceived;
  }

  if (wsUploadReceived >= wsUploadSize) finishWsUpload(num);
}

// WebSocket event handler for fast binary uploads
// Protocol:
//   1. Client sends TEXT message: "START:<filename>:<size>:<path>"
//   2. Client sends BINARY messages with file data chunks
//   3. Server sends TEXT "PROGRESS:<received>:<total>" after each chunk
//   4. Server sends TEXT "DONE" or "ERROR:<message>" when complete
void CrossPointWebServer::onWebSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (num < WEBSOCKETS_SERVER_CLIENT_MAX) wsLastActivity[num] = type == WStype_DISCONNECTED ? 0 : millis();
  switch (type) {
    case WStype_DISCONNECTED:
      LOG_DBG("WS", "Client %u disconnected", num);
      // Only clean up if this is the client that owns the active upload.
      // A new client may have already started a fresh upload before this
      // DISCONNECTED event fires (race condition on quick cancel + retry).
      if (num == wsUploadClientNum && wsUploadInProgress && wsUploadFile) {
        abortWsUpload("WS");
      }
      break;

    case WStype_CONNECTED: {
      LOG_DBG("WS", "Client %u connected", num);
      break;
    }

    case WStype_TEXT: {
      // Parse control messages
      String msg = String((char*)payload);
      LOG_DBG("WS", "Text from client %u: %s", num, msg.c_str());

      if (msg.startsWith("START:")) startWsUpload(num, msg);
      break;
    }

    case WStype_BIN:
      receiveWsUpload(num, payload, length);
      break;

    default:
      break;
  }
}
