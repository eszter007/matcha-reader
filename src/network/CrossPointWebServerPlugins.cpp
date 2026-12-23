#include <ArduinoJson.h>
#include <BookKey.h>
#include <CardFiles.h>
#include <Crypto.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MD5Builder.h>
#include <Memory.h>
#include <ResumableFetch.h>
#include <SdCardFontRegistry.h>
#include <SecureHttpClient.h>
#include <Utf8.h>
#include <Util.h>
#include <WolfsslCrypto.h>
#include <base64.h>
#include <wolfssl/wolfcrypt/aes.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "CrossPointSettings.h"
#include "CrossPointWebServer.h"
#include "PluginFetchRequest.h"
#include "ProtectedPaths.h"
#include "WifiPowerSaveGuard.h"
#include "html/PluginsPageHtml.generated.h"
#include "html/RunnerPageHtml.generated.h"
#include "util/FileChanges.h"
#include "util/PluginHttp.h"
#include "util/PluginLocations.h"
#include "util/TaskWatchdog.h"

// ---------------------------------------------------------------------------
// Browser-side plugins (JS on the SD card)
// ---------------------------------------------------------------------------

namespace {

// A path component is safe if it has no separators or parent refs.
bool safeComponent(const String& s) {
  return !s.isEmpty() && s.indexOf('/') < 0 && s.indexOf('\\') < 0 && s.indexOf("..") < 0;
}

const char* pluginContentType(const String& file) {
  if (file.endsWith(".js")) return "application/javascript";
  if (file.endsWith(".css")) return "text/css";
  if (file.endsWith(".html")) return "text/html";
  if (file.endsWith(".json")) return "application/json";
  if (file.endsWith(".svg")) return "image/svg+xml";
  return "application/octet-stream";
}

}  // namespace

bool CrossPointWebServer::readJsonBody(JsonDocument& out, const ErrorFormat format) const {
  const bool text = format == ErrorFormat::Text;
  if (!server->hasArg("plain")) {
    server->send(400, text ? "text/plain" : "application/json",
                 text ? "Missing JSON body" : "{\"error\":\"missing body\"}");
    return false;
  }
  const DeserializationError err = deserializeJson(out, server->arg("plain"));
  if (!err) return true;
  if (text) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
  } else {
    server->send(400, "application/json", "{\"error\":\"bad json\"}");
  }
  return false;
}

void CrossPointWebServer::sendJson(const JsonDocument& doc) const {
  String out;
  if (!out.reserve(measureJson(doc))) {
    LOG_ERR("WEB", "OOM: JSON response");
    server->send(503, "application/json", "{\"error\":\"out of memory\"}");
    return;
  }
  serializeJson(doc, out);
  server->send(200, "application/json", out);
}

bool CrossPointWebServer::rejectIfPluginsDisabled() const {
  if (SETTINGS.pluginsEnabled) return false;
  server->send(403, "text/plain", "plugin system disabled");
  return true;
}

// GET /api/plugins -> all installed plugins, including native-only plugins.
// Browser hosts check hasPluginJs before loading a script.
void CrossPointWebServer::handlePluginList() const {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  JsonDocument filter;
  for (const char* field : {"title", "version", "author", "mount"}) filter[field] = true;

  for (const auto& e : PluginLocations::scanPlugins()) {
    JsonObject obj = arr.add<JsonObject>();
    obj["name"] = e.name;
    obj["dir"] = e.dir;         // the plugin keeps its own files here
    obj["title"] = e.name;      // overridden by manifest below
    obj["mount"] = "settings";  // default mount point
    obj["hasPluginJs"] = e.hasPluginJs;
    const auto readMetadata = [&](const char* filename) {
      std::string raw;
      const size_t maxBytes = strcmp(filename, "manifest.json") == 0 ? 64 * 1024 : 8192;
      if (!Storage.readFileToString("WEB", e.dir + "/" + filename, maxBytes, raw)) return;
      JsonDocument metadata;
      if (deserializeJson(metadata, raw, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;
      for (const char* field : {"title", "version", "author", "mount"}) {
        if (metadata[field].is<const char*>()) obj[field] = metadata[field].as<String>();
      }
    };
    if (e.hasManifest) readMetadata("manifest.json");
    if (e.hasDevice) readMetadata("device.json");
  }

  if (doc.overflowed()) {
    server->send(503, "application/json", "{\"error\":\"out of memory\"}");
    return;
  }
  sendJson(doc);
}

// GET /plugin?name=<plugin>&file=<file> -> serve /.crosspoint/plugins/<plugin>/<file>
void CrossPointWebServer::handlePluginFile() const {
  const String name = server->arg("name");
  const String file = server->arg("file");
  if (!safeComponent(name) || !safeComponent(file)) {
    server->send(400, "text/plain", "bad plugin path");
    return;
  }
  const std::string pluginDir = PluginLocations::findPluginDir(name.c_str());
  if (pluginDir.empty()) {
    server->send(404, "text/plain", "not found");
    return;
  }
  const std::string path = pluginDir + "/" + file.c_str();
  HalFile f = Storage.open(path.c_str(), O_RDONLY);
  if (!f || !f.isOpen() || f.isDirectory()) {
    server->send(404, "text/plain", "not found");
    return;
  }

  // A content hash, not size and date: without a set clock files can share a
  // timestamp, and a plugin update can keep the same size.
  MD5Builder md5;
  md5.begin();
  uint8_t chunk[512];
  int got;
  while ((got = f.read(chunk, sizeof(chunk))) > 0) {
    md5.add(chunk, static_cast<size_t>(got));
    resetTaskWatchdogIfSubscribed();
  }
  if (got < 0 || !f.seek(0)) {
    LOG_ERR("WEB", "Plugin file read failed: %s", path.c_str());
    server->send(500, "text/plain", "Failed to read file");
    return;
  }
  md5.calculate();
  const String etag = "\"" + md5.toString() + "\"";
  // no-cache: the browser keeps the file but revalidates it on every load.
  server->sendHeader("ETag", etag);
  server->sendHeader("Cache-Control", "no-cache");
  if (server->header("If-None-Match") == etag) {
    server->send(304);
    return;
  }
  server->setContentLength(f.size());
  server->send(200, pluginContentType(file), "");
  streamFileToClient(f);
}

// POST /api/relay {plugin, method, url, headers:{}, body}
//   -> 200 with the upstream body raw, its status in X-Relay-Status and its
//      headers in X-Relay-Headers ([[name, value], ...] JSON, duplicates kept)
// Lets a plugin make an outbound HTTP(S) call the browser can't (CORS): the
// device makes it via SecureNet. Sending the body raw avoids escaping it into
// JSON on the device; CrossPoint.relay() rebuilds {status, headers, body}.
void CrossPointWebServer::handleRelay() {
  if (rejectIfPluginsDisabled()) return;
  JsonDocument req;
  if (!readJsonBody(req)) return;
  const String plugin = req["plugin"] | "";
  const std::string url = req["url"] | "";
  const std::string method = req["method"] | "GET";
  if (!safeComponent(plugin) || url.empty()) {
    server->send(400, "application/json", "{\"error\":\"missing plugin/url\"}");
    return;
  }
  pluginhttp::Headers headers;
  pluginhttp::readHeaders(req["headers"], headers);
  const std::string body = req["body"] | "";
  // All values needed below now have independent storage. Drop both copies of
  // the inbound JSON before wolfSSL allocates its handshake working set.
  req.clear();
  req.shrinkToFit();
  releaseRequestArguments(server.get());

  suspendTransferServices();
  ScopedCleanup resumeServices{[this] { resumeTransferServices(); }};
  LOG_DBG("WEB", "Relay TLS start: heap %u, max block %u: %s", (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap(), url.c_str());

  // The body is forwarded as it arrives and never buffered whole; the cap keeps
  // large files on /api/fetch.
  static constexpr size_t RELAY_BODY_LIMIT = 64 * 1024;
  size_t sent = 0;
  bool chunked = false;
  bool complete = false;
  const int status = pluginhttp::requestStream(
      nullptr, url, method, body, headers,
      [&](const int upstreamStatus, const pluginhttp::Headers& respHeaders, const long contentLength) {
        if (contentLength > static_cast<long>(RELAY_BODY_LIMIT)) {
          LOG_ERR("WEB", "Relay body of %ld bytes is over the %u byte cap", contentLength,
                  static_cast<unsigned>(RELAY_BODY_LIMIT));
          return false;
        }
        String headersJson;
        {  // TLS is open: free the document before the header copies below
          JsonDocument headersDoc;
          JsonArray headerArray = headersDoc.to<JsonArray>();
          for (const auto& h : respHeaders) {
            JsonArray pair = headerArray.add<JsonArray>();
            pair.add(h.first);
            pair.add(h.second);
          }
          serializeJson(headersDoc, headersJson);
        }
        server->sendHeader("X-Relay-Status", String(upstreamStatus));
        server->sendHeader("X-Relay-Headers", headersJson);
        chunked = contentLength < 0;
        server->setContentLength(chunked ? CONTENT_LENGTH_UNKNOWN : static_cast<size_t>(contentLength));
        server->send(200, "application/octet-stream", "");
        return true;
      },
      [&](const uint8_t* data, const size_t len) {
        if (len > RELAY_BODY_LIMIT - sent) {
          LOG_ERR("WEB", "Relay body is over the %u byte cap", static_cast<unsigned>(RELAY_BODY_LIMIT));
          return false;
        }
        server->sendContent(reinterpret_cast<const char*>(data), len);
        sent += len;
        return server->client().connected() != 0;
      },
      complete,
      [] {
        // This task is subscribed to the task WDT for the whole web-server
        // session: feed it while a slow peer keeps the request waiting.
        resetTaskWatchdogIfSubscribed();
        return false;  // never aborts; only feeds
      });
  // Nothing sent yet: a transport failure or a body over the cap (the device
  // log names which).
  if (status < 0) {
    server->send(502, "application/json", "{\"error\":\"relay failed; large bodies need /api/fetch\"}");
    return;
  }
  // The 200 is already out. Closing early makes the browser's read fail instead
  // of returning a short body.
  if (!complete) {
    server->client().stop();
    return;
  }
  if (chunked) server->sendContent("");
}

namespace {

// One /api/crypto operation: decodes its base64 fields and fills `resp`. The
// methods return false when they have already answered with an out-of-memory error.
class CryptoOperation {
 public:
  CryptoOperation(WebServer& server, JsonDocument& req) : server(server), req(req) {}

  JsonDocument resp;

  bool run() {
    if (!dispatch(req["op"] | "")) return false;
    if (encodeFailed || resp.overflowed()) return outOfMemory("response");
    return true;
  }

 private:
  struct Bytes {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
    // Never null, so an empty field is still a valid zero-length input.
    const uint8_t* ptr() const {
      static constexpr uint8_t EMPTY = 0;
      return data ? data.get() : &EMPTY;
    }
  };

  WebServer& server;
  JsonDocument& req;
  freeink::content::WolfsslCrypto crypto;
  bool decodeOom = false;
  bool encodeFailed = false;

  bool dispatch(const std::string_view op) {
    if (op == "random") return random();
    if (op == "sha1") return sha1();
    if (op == "aesenc") return aesEncrypt();
    if (op == "aesdec") return aesDecrypt();
    if (op == "sha256") return sha256();
    if (op == "rsadec") return rsaDecrypt();
    if (op == "keygen") return generateKey();
    if (op == "pubencrypt") return publicEncrypt();
    if (op == "sign") return sign();
    if (op == "pkcs12") return extractPkcs12();
    resp["error"] = "unknown op";
    return true;
  }

  bool outOfMemory(const char* operation) {
    LOG_ERR("WEB", "OOM: crypto %s", operation);
    server.send(503, "application/json", "{\"error\":\"out of memory\"}");
    return false;
  }

  // Nothrow decode of a base64 field: a bundle-sized input under heap pressure
  // must fail the op, not abort() the device (-fno-exceptions). The cap keeps
  // a LAN client from posting a multi-megabyte value; crypto inputs (keys,
  // certs, PKCS#12 bundles) are a few KB.
  Bytes decode(const char* field) {
    static constexpr size_t MAX_CRYPTO_FIELD = 64 * 1024;
    Bytes out;
    const char* v = req[field].as<const char*>();
    const size_t encodedLen = v ? strlen(v) : 0;
    if (encodedLen == 0 || encodedLen > MAX_CRYPTO_FIELD) return out;
    const size_t cap = encodedLen * 3 / 4 + 3;
    out.data = makeUniqueNoThrow<uint8_t[]>(cap);
    if (!out.data) decodeOom = true;
    const int32_t n = out.data ? freeink::content::base64Decode(v, encodedLen, out.data.get(), cap) : -1;
    out.size = n < 0 ? 0 : static_cast<size_t>(n);
    return out;
  }

  void setEncoded(const char* name, const uint8_t* data, const size_t size) {
    const uint8_t empty = 0;
    if (size == 0) data = &empty;
    const String encoded = base64::encode(data, size);
    if ((size && encoded.isEmpty()) || encoded == "-FAIL-") {
      encodeFailed = true;
      return;
    }
    resp[name] = encoded;
  }
  void setEncoded(const char* name, const std::vector<uint8_t>& data) { setEncoded(name, data.data(), data.size()); }

  bool random() {
    static constexpr int MAX_RANDOM_BYTES = 4096;  // generous for keys/salts/tokens; blocks a runaway allocation
    const int n = std::clamp(static_cast<int>(req["len"] | 16), 0, MAX_RANDOM_BYTES);
    auto out = makeUniqueNoThrow<uint8_t[]>(n);
    if (n && !out) return outOfMemory("random output");
    if (n) crypto.randomBytes(out.get(), n);
    setEncoded("data", out.get(), n);
    return true;
  }

  bool sha1() {
    const Bytes d = decode("data");
    if (decodeOom) return outOfMemory("input");
    uint8_t h[20];
    crypto.sha1(d.ptr(), d.size, h);
    setEncoded("data", h, 20);
    return true;
  }

  bool sha256() {
    const Bytes d = decode("data");
    if (decodeOom) return outOfMemory("input");
    uint8_t h[32];
    crypto.sha256(d.ptr(), d.size, h);
    setEncoded("data", h, 32);
    return true;
  }

  bool aesEncrypt() {
    const Bytes k = decode("key"), iv = decode("iv"), d = decode("data");
    if (decodeOom) return outOfMemory("input");
    if (k.size != 16 || iv.size != 16) {
      resp["error"] = "key/iv must be 16 bytes";
      return true;
    }
    const size_t outSize = ((d.size / 16) + 1) * 16;
    auto out = makeUniqueNoThrow<uint8_t[]>(outSize);
    // Pad inside the output buffer; the SDK helper allocates a second copy.
    auto aes = makeUniqueNoThrow<Aes>();
    if (!out || !aes) return outOfMemory("AES output");
    memcpy(out.get(), d.ptr(), d.size);
    memset(out.get() + d.size, static_cast<int>(outSize - d.size), outSize - d.size);
    if (wc_AesSetKey(aes.get(), k.ptr(), 16, iv.ptr(), AES_ENCRYPTION) == 0 &&
        wc_AesCbcEncrypt(aes.get(), out.get(), out.get(), outSize) == 0)
      setEncoded("data", out.get(), outSize);
    else
      resp["error"] = "aesenc failed";
    return true;
  }

  bool aesDecrypt() {
    const Bytes k = decode("key"), iv = decode("iv"), d = decode("data");
    if (decodeOom) return outOfMemory("input");
    if (k.size != 16 || iv.size != 16) {
      resp["error"] = "key/iv must be 16 bytes";
      return true;
    }
    if (d.size % 16 != 0) {
      resp["error"] = "data not block-aligned";
      return true;
    }
    auto out = makeUniqueNoThrow<uint8_t[]>(d.size);
    if (d.size && !out) return outOfMemory("AES output");
    uint8_t empty = 0;
    if (crypto.aes128CbcDecrypt(k.ptr(), iv.ptr(), d.ptr(), d.size, d.size ? out.get() : &empty))
      setEncoded("data", out.get(), d.size);
    else
      resp["error"] = "aesdec failed";
    return true;
  }

  // Raw private-key operation with a caller-supplied PKCS#8 key; the caller
  // removes the padding.
  bool rsaDecrypt() {
    const Bytes priv = decode("private"), d = decode("data");
    if (decodeOom) return outOfMemory("input");
    static constexpr size_t MAX_MODULUS = 512;
    auto out = makeUniqueNoThrow<uint8_t[]>(MAX_MODULUS);
    if (!out) return outOfMemory("RSA output");
    const int32_t n = crypto.rsaPrivateRaw(priv.ptr(), priv.size, d.ptr(), d.size, out.get(), MAX_MODULUS);
    if (n > 0)
      setEncoded("data", out.get(), static_cast<size_t>(n));
    else
      resp["error"] = "rsadec failed";
    return true;
  }

  bool generateKey() {
    freeink::content::RsaKeyPairDer kp;
    if (crypto.rsaGenerate(&kp)) {
      setEncoded("public", kp.spki);
      setEncoded("private", kp.pkcs8);
    } else {
      resp["error"] = "keygen failed: " + crypto.lastError;
    }
    return true;
  }

  bool publicEncrypt() {
    const Bytes cert = decode("cert"), d = decode("data");
    if (decodeOom) return outOfMemory("input");
    auto out = makeUniqueNoThrow<uint8_t[]>(512);  // off the stack; RSA output up to 4096-bit
    if (!out) return outOfMemory("RSA output");
    size_t olen = 0;
    if (crypto.rsaPublicEncrypt(cert.ptr(), cert.size, d.ptr(), d.size, out.get(), 512, &olen))
      setEncoded("data", out.get(), olen);
    else
      resp["error"] = "pubencrypt failed: " + crypto.lastError + " (cert " + std::to_string(cert.size) + "B, data " +
                      std::to_string(d.size) + "B)";
    return true;
  }

  bool sign() {
    const Bytes priv = decode("private"), h = decode("hash");
    if (decodeOom) return outOfMemory("input");
    uint8_t sig[128];
    if (h.size != 20)
      resp["error"] = "hash must be 20 bytes";
    else if (crypto.rsaPrivateSignRaw(priv.ptr(), priv.size, h.ptr(), sig))
      setEncoded("data", sig, 128);
    else
      resp["error"] = "sign failed";
    return true;
  }

  bool extractPkcs12() {
    const Bytes p12 = decode("data");
    if (decodeOom) return outOfMemory("input");
    const std::string pw = req["password"] | "";
    // The decoded bundle no longer depends on the request document. Reclaim
    // its large base64 string before the KDF and certificate parsing begin.
    req.clear();
    std::vector<uint8_t> key, cert;
    if (p12.size == 0) {
      resp["error"] = "pkcs12 failed: bundle missing, invalid, or out of memory";
    } else if (crypto.pkcs12Extract(p12.ptr(), p12.size, pw, &key, &cert)) {
      setEncoded("key", key);
      setEncoded("cert", cert);
    } else {
      resp["error"] = "pkcs12 failed: " + crypto.lastError;
    }
    return true;
  }
};

}  // namespace

// POST /api/crypto {op, ...base64 fields...} -> {data|public|private|key|cert, ...}
// Generic wolfSSL primitives (hash, random, AES, RSA, PKCS#12) a plugin can use.
// Stateless; keys are base64 in the request/reply.
void CrossPointWebServer::handleCrypto() {
  if (rejectIfPluginsDisabled()) return;
  JsonDocument req;
  if (!readJsonBody(req)) return;
  CryptoOperation operation(*server, req);
  if (operation.run()) sendJson(operation.resp);
}

namespace {

// Opens <dest>.part: a new file for a download from the start, or the kept one at
// its end for a later segment. Answers with an error and returns false on failure.
bool openFetchPart(WebServer& server, const PluginFetchRequest& request, const std::string& part, HalFile& file) {
  if (request.offset == 0) {
    // Mirror handlePluginFs(): create missing parents so a plugin's first fetch
    // into a fresh subfolder (e.g. /.crosspoint/plugins/<name>/) doesn't fail
    // before anything has a chance to create it.
    const size_t lastSlash = request.dest.rfind('/');
    if (lastSlash != std::string::npos && lastSlash > 0) {
      Storage.ensureDirectoryExists(request.dest.substr(0, lastSlash).c_str());
    }
    Storage.remove(part.c_str());
    if (!Storage.openFileForWrite("PLG", part, file)) {
      server.send(500, "application/json", "{\"error\":\"cannot create file\"}");
      return false;
    }
    return true;
  }
  file = Storage.open(part.c_str(), O_RDWR | O_AT_END);
  const size_t existingSize = file ? file.size() : 0;
  if (!file || existingSize != request.offset) {
    if (file) file.close();
    char msg[96];
    snprintf(msg, sizeof(msg), "{\"error\":\"offset mismatch\",\"bytes\":%u}", (unsigned)existingSize);
    server.send(409, "application/json", msg);
    return false;
  }
  return true;
}

// The browser's side of a fetch. A phone may discard an HTTP response that sends
// no bytes for several minutes even while the device is actively downloading
// upstream. Start a chunked JSON response only once the operation becomes
// long-running, then send JSON whitespace to keep that connection active.
class FetchReply {
 public:
  FetchReply(WebServer& server, const unsigned long now) : server(server), lastHeartbeat(now) {}

  void keepAlive() {
    const unsigned long now = millis();
    if (now - lastHeartbeat < 5000) return;
    lastHeartbeat = now;
    if (!server.client().connected()) return;
    if (!started) {
      server.setContentLength(CONTENT_LENGTH_UNKNOWN);
      server.send(200, "application/json", "");
      started = true;
    }
    server.sendContent(" \n", 2);
  }

  void finish(const int code, const String& payload) {
    if (!started) {
      server.send(code, "application/json", payload);
      return;
    }
    if (server.client().connected()) {
      server.sendContent(payload);
      server.sendContent("", 0);
    }
  }

 private:
  WebServer& server;
  unsigned long lastHeartbeat;
  bool started = false;
};

// Downloads one /api/fetch request into its open .part file, installs the file
// when it is complete, and answers the browser.
class PluginFetch {
 public:
  PluginFetch(WebServer& server, const PluginFetchRequest& request, const pluginhttp::Headers& headers,
              const std::string& part, HalFile& file)
      : server(server),
        request(request),
        headers(headers),
        part(part),
        file(file),
        segmentLimit(request.segmentLimit),
        written(request.offset),
        nextHeapLog(request.offset),
        startedAt(millis()),
        reply(server, startedAt) {}

  void run() {
    if (request.resumable) {
      downloadResumable();
    } else {
      downloadOnce();
    }
    if (file.isOpen()) {
      file.flush();
      if (!file.close()) {  // writes the final size: without it the file is not complete
        sdFull = true;
        result.complete = false;
        segmentBoundary = false;
      }
    }
    finish();
  }

 private:
  WebServer& server;
  const PluginFetchRequest& request;
  const pluginhttp::Headers& headers;
  const std::string& part;
  HalFile& file;
  size_t segmentLimit;
  size_t written;
  size_t nextHeapLog;
  bool sdFull = false;
  bool segmentBoundary = false;
  const unsigned long startedAt;
  FetchReply reply;
  freeink::FetchResult result;
  // A failed single request's first bytes, so the plugin can tell why. The
  // resumable GET's transport discards error bodies.
  static constexpr size_t ERROR_BODY_LIMIT = 512;
  std::string errorBody;

  bool write(const uint8_t* data, const size_t len) {
    resetTaskWatchdogIfSubscribed();
    const size_t writeLen = segmentLimit > 0 ? std::min(len, request.offset + segmentLimit - written) : len;
    if (file.write(data, writeLen) != writeLen) {
      sdFull = true;
      return false;
    }
    written += writeLen;
    // Heap trajectory during the transfer: a steady value rules RAM out of a
    // mid-body failure; a falling one implicates it.
    if (written >= nextHeapLog) {
      LOG_DBG("WEB", "Fetch %u bytes, heap %u", (unsigned)written, (unsigned)ESP.getFreeHeap());
      nextHeapLog = written + 1024 * 1024;
    }
    reply.keepAlive();
    // A bounded segment stops here; the next browser request resumes from
    // `written` with Range.
    if (segmentLimit > 0 && written - request.offset >= segmentLimit) {
      segmentBoundary = true;
      return false;
    }
    return true;
  }

  // Range ignored: the body restarts from byte 0, so rewrite the .part from
  // this one response. A later segment would restart again, so finish the
  // whole body in this request.
  bool rewind() {
    if (request.offset > 0) {
      LOG_INF("WEB", "Fetch Range ignored at %u; downloading the whole body", (unsigned)request.offset);
      segmentLimit = 0;
    }
    file.close();
    written = 0;
    nextHeapLog = 0;
    return Storage.openFileForWrite("PLG", part, file);
  }

  // Polled in every transport wait loop and by connect(): the write callback only
  // runs when bytes arrive, and with the 60s no-data timeout a server stall would
  // starve this task's WDT subscription.
  bool feedWatchdog() {
    resetTaskWatchdogIfSubscribed();
    reply.keepAlive();
    return false;  // never aborts; only feeds
  }

  static void configureClient(freeink::SecureHttpClient& http) {
    http.setUserAgent("CrossPoint");
    // The SecureNet transport ships no CA bundle, so peer verification always
    // fails (wolfSSL -188); skip it like HttpDownloader does. Traffic stays
    // TLS-encrypted, just unauthenticated.
    http.setInsecure();
    // Some delivery servers assemble books on the fly and can stall mid-body
    // while packaging; the default 15s no-data timeout truncates those downloads.
    http.setTimeout(60000);
  }

  // Handshake before the client copies the headers: a several-KB session
  // cookie would otherwise take heap the handshake needs. A failed connect
  // is retried, and reported, by the request itself.
  void connectAndAddHeaders(freeink::SecureHttpClient& http) {
    if (!headers.empty()) http.connect([this] { return feedWatchdog(); });
    for (const auto& header : headers) http.addHeader(header.first, header.second);
  }

  // Resume and Range-restart handling live in fetchResumable (ResumableFetch.h).
  void downloadResumable() {
    freeink::FetchOptions options;
    options.startOffset = request.offset;
    freeink::FetchSink sink;
    sink.write = [this](const uint8_t* data, size_t len) { return write(data, len); };
    sink.rewind = [this] { return rewind(); };
    result = freeink::fetchResumable(
        request.url, options,
        [this](freeink::SecureHttpClient& http, const bool sameOrigin) {
          configureClient(http);
          // The plugin's headers (typically its Authorization) stay with the
          // starting origin; a redirect to another server gets none of them.
          if (sameOrigin) connectAndAddHeaders(http);
        },
        sink, [this] { return feedWatchdog(); });
  }

  void downloadOnce() {
    freeink::SecureHttpClient http;  // redirects are not followed (SDK default)
    configureClient(http);
    if (!http.begin(request.url)) {
      result.status = -1;
      return;
    }
    connectAndAddHeaders(http);
    result.status = http.sendRequest(
        request.method.c_str(), reinterpret_cast<const uint8_t*>(request.body.data()), request.body.size(),
        [this, &http](const uint8_t* data, size_t len) {
          const int status = http.getStatus();
          if (status >= 200 && status < 300) return write(data, len);
          errorBody.append(reinterpret_cast<const char*>(data), std::min(len, ERROR_BODY_LIMIT - errorBody.size()));
          resetTaskWatchdogIfSubscribed();
          return errorBody.size() < ERROR_BODY_LIMIT;  // stop once the limit is kept
        },
        [this] { return feedWatchdog(); });
    result.bytes = written;
    result.total = http.hasContentLength() ? http.getContentLength() : 0;
    result.stopped = sdFull;
    result.complete = result.status >= 200 && result.status < 300 && http.responseComplete() && !sdFull;
  }

  bool installPart() const {
    if (SdCardFontRegistry::isInFontRoot(request.dest.c_str())) return SdCardFontRegistry::replaceFont(request.dest);
    return cardfiles::replaceFile(part, request.dest);
  }

  void finish() {
    const int status = result.status;
    const size_t totalExpected = result.total;
    bool complete = result.complete || (segmentBoundary && totalExpected > 0 && written >= totalExpected);

    const bool ok2xx = status >= 200 && status < 300;
    // A bounded segment ended mid-body: the browser requests the next one, so
    // the .part stays and nothing is installed yet.
    const bool midSegment = segmentBoundary && !complete && ok2xx;

    if (!complete && ok2xx && !midSegment) {
      Storage.remove(part.c_str());
      char msg[96];
      const char* error = sdFull ? "sd write failed" : "download truncated";
      // complete:false matters once the heartbeat has committed HTTP 200 chunked:
      // it is the only signal fetchToSd()'s resume loop still sees on this path
      // (it then detects zero progress and throws instead of returning success).
      snprintf(msg, sizeof(msg), "{\"error\":\"%s\",\"bytes\":%u,\"complete\":false}", error, (unsigned)written);
      LOG_ERR("WEB", "Fetch failed after %u bytes in %lu ms: %s", (unsigned)written, millis() - startedAt,
              request.url.c_str());
      reply.finish(502, msg);
      return;
    }

    JsonDocument resp;
    if (!ok2xx) {
      Storage.remove(part.c_str());
      resp["error"] = status < 0 ? "transport failure" : "http status";
      // The cap may have cut a UTF-8 character: drop its partial tail.
      errorBody.resize(utf8SafeTruncateBuffer(errorBody.data(), static_cast<int>(errorBody.size())));
      if (!errorBody.empty()) resp["body"] = errorBody;
    } else if (complete && !installPart()) {
      // After an interrupted replace, the font scan needs the .part file to restore the old font.
      if (!SdCardFontRegistry::isReplaceInterrupted(request.dest)) Storage.remove(part.c_str());
      complete = false;
      resp["error"] = "sd write failed";
    } else if (complete) {
      filechanges::written(request.dest.c_str());
    }
    resp["status"] = status;
    resp["bytes"] = written;
    resp["complete"] = complete;
    if (totalExpected > 0) resp["total"] = totalExpected;
    String out;
    serializeJson(resp, out);
    const bool browserConnected = server.client().connected();
    LOG_INF("WEB", "Fetch %s: %u bytes in %lu ms, browser %s: %s",
            midSegment ? "segment done"
            : complete ? "complete"
                       : "failed",
            (unsigned)written, millis() - startedAt, browserConnected ? "connected" : "disconnected",
            request.url.c_str());
    reply.finish(200, out);
  }
};

}  // namespace

// POST /api/fetch {plugin, url, dest, headers?, offset?, maxBytes?, method?, body?}
//   -> {status, bytes, complete, total?, error?, body?}
// Device downloads a URL straight to SD, so a large body never passes through
// the browser.
void CrossPointWebServer::handleFetch() {
  if (rejectIfPluginsDisabled()) return;
  JsonDocument req;
  if (!readJsonBody(req)) return;
  PluginFetchRequest request;
  if (const char* error = request.parse(req)) {
    server->send(400, "application/json", error);
    return;
  }

  pluginhttp::Headers requestHeaders;
  pluginhttp::readHeaders(req["headers"], requestHeaders);
  req.clear();
  req.shrinkToFit();
  releaseRequestArguments(server.get());

  // Stage in <dest>.part so an interrupted or abandoned download never sits
  // under the real name, and an existing dest survives until the new copy is complete.
  const std::string part = request.dest + ".part";
  HalFile file;
  if (!openFetchPart(*server, request, part, file)) return;

  suspendTransferServices();
  ScopedCleanup resumeServices{[this] { resumeTransferServices(); }};
  WifiPowerSaveGuard psGuard;
  PluginFetch(*server, request, requestHeaders, part, file).run();
}

// POST /api/plugin-fs?plugin=<name>&path=<path> with the file contents as a
// multipart file part. A plugin writes a small file to SD. Multipart, not a raw
// body: WebServer turns a plain body into a NUL-terminated String (truncating
// binary data) and buffers all of it first, while file parts stream in chunks.
void CrossPointWebServer::handlePluginFsUpload() {
  static constexpr size_t MAX_PLUGIN_FILE = 256 * 1024;
  auto& st = pluginFsUpload;
  const HTTPUpload& part = server->upload();
  const auto fail = [&st](const int status, const char* error) {
    if (st.file.isOpen()) st.file.close();  // explicit: remove follows on the same path
    if (!st.tmp.empty()) Storage.remove(st.tmp.c_str());
    st.errorStatus = status;
    st.error = error;
  };

  switch (part.status) {
    case UPLOAD_FILE_START: {
      if (st.file.isOpen()) st.file.close();
      st.path = server->arg("path").c_str();
      st.tmp.clear();
      st.bytes = 0;
      st.started = true;
      st.errorStatus = 0;
      st.error = nullptr;
      if (!SETTINGS.pluginsEnabled) {
        fail(403, "plugin system disabled");
        return;
      }
      const String plugin = server->arg("plugin");
      if (!safeComponent(plugin) || !protectedpaths::isPluginPath(st.path)) {
        LOG_ERR("WEB", "Rejected plugin file write: plugin='%s' path='%s'", plugin.c_str(), st.path.c_str());
        fail(400, "bad path");
        return;
      }
      // ensureDirectoryExists() creates missing parents along the way, so this
      // covers any depth under /.crosspoint/plugins/<name>/... in one call.
      const size_t lastSlash = st.path.rfind('/');
      if (lastSlash != std::string::npos && lastSlash > 0) {
        Storage.ensureDirectoryExists(st.path.substr(0, lastSlash).c_str());
      }
      st.tmp = st.path + ".tmp";
      Storage.remove(st.tmp.c_str());
      if (!Storage.openFileForWrite("PLG", st.tmp, st.file)) fail(500, "cannot write");
      return;
    }
    case UPLOAD_FILE_WRITE:
      if (st.errorStatus) return;
      if (part.currentSize > MAX_PLUGIN_FILE - st.bytes) {
        fail(413, "too large");
        return;
      }
      resetTaskWatchdogIfSubscribed();
      if (st.file.write(part.buf, part.currentSize) != part.currentSize) {
        fail(500, "sd write failed");
        return;
      }
      st.bytes += part.currentSize;
      return;
    case UPLOAD_FILE_END:
      if (st.errorStatus) return;
      // close() writes the final size: a failed close must not replace the old file.
      if (!st.file.close()) {
        fail(500, "sd write failed");
        return;
      }
      // An empty body must not replace existing credentials with nothing.
      if (st.bytes == 0) {
        fail(400, "empty body");
      } else if (!cardfiles::replaceFile(st.tmp, st.path)) {
        fail(500, "sd write failed");
      } else {
        filechanges::written(st.path.c_str());
      }
      return;
    case UPLOAD_FILE_ABORTED:
      fail(400, "upload aborted");
      return;
  }
}

void CrossPointWebServer::handlePluginFs() {
  auto& st = pluginFsUpload;
  if (!SETTINGS.pluginsEnabled && !st.started) {
    server->send(403, "text/plain", "plugin system disabled");
    return;
  }
  if (!st.started) {
    server->send(400, "application/json", "{\"error\":\"missing file part\"}");
  } else if (st.errorStatus) {
    char msg[64];
    snprintf(msg, sizeof(msg), "{\"error\":\"%s\"}", st.error);
    server->send(st.errorStatus, "application/json", msg);
  } else {
    JsonDocument resp;
    resp["ok"] = true;
    resp["bytes"] = st.bytes;
    sendJson(resp);
  }
  st.started = false;
}

// POST /api/book-key {path, key (base64, 16 or 32 bytes), expires?} -> {ok}
// Stores a protected book's content key, wrapped to this device, as
// "<path>.key" for the reader to open the book with.
void CrossPointWebServer::handleBookKey() {
  if (rejectIfPluginsDisabled()) return;
  JsonDocument req;
  if (!readJsonBody(req)) return;
  const std::string path = req["path"] | "";
  const char* keyB64 = req["key"] | "";
  const int64_t expires = req["expires"] | static_cast<int64_t>(0);
  uint8_t key[bookkey::MAX_KEY_LEN];
  const int32_t n = freeink::content::base64Decode(keyB64, strlen(keyB64), key, sizeof(key));
  if (!protectedpaths::isPluginPath(path) || (n != 16 && n != 32) || expires < 0) {
    server->send(400, "application/json", "{\"error\":\"bad path/key\"}");
    return;
  }
  if (!bookkey::write(path, key, static_cast<size_t>(n), expires)) {
    server->send(500, "application/json", "{\"error\":\"cannot store key\"}");
    return;
  }
  server->send(200, "application/json", "{\"ok\":true}");
}

// Served even while plugins are disabled: its empty state tells the user how to enable them.
void CrossPointWebServer::handlePluginsPage() const {
  sendStaticContent(server.get(), PluginsPageHtml, sizeof(PluginsPageHtml), PluginsPageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served plugins page");
}

void CrossPointWebServer::handlePluginRunnerPage() const {
  if (rejectIfPluginsDisabled()) return;
  sendStaticContent(server.get(), RunnerPageHtml, sizeof(RunnerPageHtml), RunnerPageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served plugin runner page");
}

CrossPointWebServer::PluginJob* CrossPointWebServer::allocPluginJob() {
  if (!pluginJobs) pluginJobs = makeUniqueNoThrow<PluginJob[]>(MAX_PLUGIN_JOBS);
  PluginJob* best = nullptr;
  for (PluginJob& job : pluginJobSlots()) {
    if (job.state == JOB_EMPTY) return &job;
    const bool finished = job.state == JOB_DONE || job.state == JOB_ERROR;
    if (finished && (!best || job.updatedAt < best->updatedAt)) best = &job;
  }
  return best;
}

// POST /api/plugin-jobs {plugin, action, args?} -> {id}
void CrossPointWebServer::handlePluginJobSubmit() {
  if (rejectIfPluginsDisabled()) return;
  JsonDocument req;
  if (!readJsonBody(req)) return;
  const String plugin = req["plugin"] | "";
  const String action = req["action"] | "";
  // The claim response embeds action without JSON escaping.
  const auto identifierSafe = [](const String& s) {
    for (const char c : s) {
      if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.') return false;
    }
    return !s.isEmpty();
  };
  if (!safeComponent(plugin) || !identifierSafe(action) || plugin.length() >= sizeof(PluginJob::plugin) ||
      action.length() >= sizeof(PluginJob::action) ||
      (!req["args"].isNull() && measureJson(req["args"]) >= sizeof(PluginJob::args))) {
    server->send(400, "application/json", "{\"error\":\"bad plugin/action/args\"}");
    return;
  }
  PluginJob* job = allocPluginJob();
  if (!job) {
    server->send(503, "application/json",
                 pluginJobs ? "{\"error\":\"job queue full\"}" : "{\"error\":\"out of memory\"}");
    return;
  }
  *job = PluginJob{};
  job->id = nextPluginJobId++;
  job->state = JOB_PENDING;
  job->updatedAt = millis();
  snprintf(job->plugin, sizeof(job->plugin), "%s", plugin.c_str());
  snprintf(job->action, sizeof(job->action), "%s", action.c_str());
  if (!req["args"].isNull()) serializeJson(req["args"], job->args, sizeof(job->args));
  LOG_INF("WEB", "Plugin job %u queued: %s/%s", (unsigned)job->id, job->plugin, job->action);
  char msg[48];
  snprintf(msg, sizeof(msg), "{\"id\":%u}", (unsigned)job->id);
  server->send(200, "application/json", msg);
}

// GET /api/plugin-jobs/claim?plugin=<name> -> {id, action, args} or {id:0}
void CrossPointWebServer::handlePluginJobClaim() {
  if (rejectIfPluginsDisabled()) return;
  const String plugin = server->arg("plugin");
  const uint32_t now = millis();
  for (PluginJob& job : pluginJobSlots()) {
    if (job.state == JOB_RUNNING && now - job.updatedAt > PLUGIN_JOB_LEASE_MS) {
      job.state = JOB_PENDING;
      job.updatedAt = now;
      LOG_INF("WEB", "Plugin job %u lease expired; requeued", (unsigned)job.id);
    }
    if (job.state != JOB_PENDING || plugin != job.plugin) continue;
    job.state = JOB_RUNNING;
    job.claim = nextPluginJobClaim++;
    job.updatedAt = now;
    const std::string msg = "{\"id\":" + std::to_string(job.id) + ",\"claim\":" + std::to_string(job.claim) +
                            ",\"action\":\"" + job.action + "\",\"args\":" + (job.args[0] ? job.args : "{}") + "}";
    server->send(200, "application/json", msg.c_str());
    return;
  }
  server->send(200, "application/json", "{\"id\":0}");
}

// POST /api/plugin-jobs/complete {id, claim, ok, result?} -> {ok}
// 409 when `claim` is stale: the lease expired and another runner re-claimed
// the job, so this late result must not overwrite that runner's.
void CrossPointWebServer::handlePluginJobComplete() {
  if (rejectIfPluginsDisabled()) return;
  JsonDocument req;
  if (!readJsonBody(req)) return;
  const uint32_t id = req["id"] | 0;
  const uint32_t claim = req["claim"] | 0;
  for (PluginJob& job : pluginJobSlots()) {
    if (job.id != id) continue;
    if (job.state == JOB_DONE || job.state == JOB_ERROR) {
      server->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (job.state != JOB_RUNNING) break;
    if (job.claim != claim) {
      LOG_INF("WEB", "Plugin job %u: stale completion ignored", (unsigned)id);
      server->send(409, "application/json", "{\"error\":\"stale claim\"}");
      return;
    }
    job.state = (req["ok"] | false) ? JOB_DONE : JOB_ERROR;
    job.updatedAt = millis();
    job.result[0] = '\0';
    if (!req["result"].isNull()) {
      if (measureJson(req["result"]) >= sizeof(job.result)) {
        strcpy(job.result, "{\"error\":\"result too large\"}");
      } else {
        serializeJson(req["result"], job.result, sizeof(job.result));
      }
    }
    LOG_INF("WEB", "Plugin job %u %s", (unsigned)id, job.state == JOB_DONE ? "done" : "failed");
    server->send(200, "application/json", "{\"ok\":true}");
    return;
  }
  server->send(404, "application/json", "{\"error\":\"no such running job\"}");
}

// GET /api/plugin-jobs/status?id=<n> -> {id, state, result}
void CrossPointWebServer::handlePluginJobStatus() {
  if (rejectIfPluginsDisabled()) return;
  const uint32_t id = strtoul(server->arg("id").c_str(), nullptr, 10);
  static constexpr const char* STATE_NAMES[] = {"empty", "pending", "running", "done", "error"};
  for (PluginJob& job : pluginJobSlots()) {
    if (job.id != id || job.state == JOB_EMPTY) continue;
    const std::string msg = "{\"id\":" + std::to_string(id) + ",\"state\":\"" + STATE_NAMES[job.state] +
                            "\",\"result\":" + (job.result[0] ? job.result : "null") + "}";
    server->send(200, "application/json", msg.c_str());
    return;
  }
  // Unknown: never existed, or its slot was recycled after completion.
  char msg[64];
  snprintf(msg, sizeof(msg), "{\"id\":%u,\"state\":\"unknown\",\"result\":null}", (unsigned)id);
  server->send(200, "application/json", msg);
}
