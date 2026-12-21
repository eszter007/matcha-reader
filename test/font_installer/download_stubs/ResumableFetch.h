#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// A scripted server for HttpDownloader: fetchResumable() sends fakefetch::body in chunks, as the
// SDK's does, and honours shouldAbort between them.
namespace fakefetch {
inline std::string body;
inline size_t chunkSize = 1000;
// The connection drops after this many bytes, and the server answers the Range retry with the
// whole body again (200), so the sink is rewound. 0: no drop.
inline size_t restartAfter = 0;
inline int status = 200;
inline void reset() {
  body.clear();
  chunkSize = 1000;
  restartAfter = 0;
  status = 200;
}
}  // namespace fakefetch

namespace freeink {

class SecureHttpClient {
 public:
  using DataCallback = std::function<bool(const uint8_t* data, size_t len)>;
  using AbortCallback = std::function<bool()>;
  bool begin(const std::string&) { return true; }
  void setTimeout(int) {}
  void setInsecure() {}
  void setUserAgent(const std::string&) {}
  void addHeader(const std::string&, const std::string&) {}
  void setBasicAuth(const std::string&, const std::string&) {}
  int GET(const DataCallback&, const AbortCallback& = nullptr) { return fakefetch::status; }
  int sendRequest(const char*, const uint8_t*, size_t, const DataCallback&, const AbortCallback& = nullptr) {
    return fakefetch::status;
  }
  int getStatus() const { return fakefetch::status; }
  std::string getHeader(const std::string&) const { return {}; }
  std::string getCombinedHeader(const std::string&) const { return {}; }
  bool aborted() const { return false; }
  bool hasContentLength() const { return false; }
  size_t getContentLength() const { return 0; }
  static bool resolveUrl(const std::string&, const std::string&, std::string&) { return false; }
};

inline std::string fetchOrigin(const std::string& url) { return url.substr(0, url.find('/', 8)); }

struct FetchOptions {
  size_t startOffset = 0;
  bool redirectToHttp = false;
};

struct FetchSink {
  std::function<bool(const uint8_t* data, size_t len)> write;
  std::function<bool()> rewind;
  std::function<void(size_t bytes, size_t total)> progress;
};

struct FetchResult {
  int status = 0;
  size_t bytes = 0;
  size_t total = 0;
  bool complete = false;
  bool stopped = false;
  bool aborted = false;
};

inline FetchResult fetchResumable(const std::string& url, const FetchOptions&,
                                  const std::function<void(SecureHttpClient&, bool sameOrigin)>& configure,
                                  const FetchSink& sink, const SecureHttpClient::AbortCallback& shouldAbort = nullptr) {
  FetchResult result;
  SecureHttpClient http;
  if (configure) configure(http, true);
  result.status = fakefetch::status;
  result.total = fakefetch::body.size();
  if (result.status < 200 || result.status >= 300) return result;
  const auto* data = reinterpret_cast<const uint8_t*>(fakefetch::body.data());
  bool restarted = false;
  size_t at = 0;
  while (at < fakefetch::body.size()) {
    if (shouldAbort && shouldAbort()) {
      result.aborted = true;
      return result;
    }
    if (!restarted && fakefetch::restartAfter > 0 && at >= fakefetch::restartAfter) {
      restarted = true;
      if (!sink.rewind || !sink.rewind()) {
        result.stopped = true;
        return result;
      }
      at = 0;
      result.bytes = 0;
    }
    const size_t len = std::min(fakefetch::chunkSize, fakefetch::body.size() - at);
    if (!sink.write(data + at, len)) {
      result.stopped = true;
      return result;
    }
    at += len;
    result.bytes = at;
    if (sink.progress) sink.progress(result.bytes, result.total);
  }
  (void)url;
  result.complete = true;
  return result;
}

}  // namespace freeink
