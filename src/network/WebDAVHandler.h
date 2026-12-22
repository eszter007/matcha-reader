#pragma once

#include <HalStorage.h>
#include <WebServer.h>

#include <string>

#include "WebDAVFiles.h"

class WebDAVHandler : public RequestHandler {
 public:
  // RequestHandler interface
  bool canHandle(WebServer& server, HTTPMethod method, const String& uri) override;
  bool canRaw(WebServer& server, const String& uri) override;
  void raw(WebServer& server, const String& uri, HTTPRaw& raw) override;
  bool handle(WebServer& server, HTTPMethod method, const String& uri) override;

 private:
  // PUT streaming state (raw() is called in chunks)
  static constexpr davfiles::Reply NO_PUT{500, "Write failed - incomplete upload or disk full"};
  HalFile _putFile;
  std::string _putPath;
  davfiles::Reply _putError = NO_PUT;  // status 0 while the upload is fine
  bool _putExisted = false;
  bool _putHasTemp = false;
  davfiles::Reply startPut(WebServer& s);
  void writePut(const uint8_t* data, size_t length);
  bool receiveChunkedPut(WebServer& s, HTTPRaw& raw);
  void finishPut();

  // WebDAV method handlers
  void handleOptions(WebServer& s);
  void handlePropfind(WebServer& s);
  void handleGet(WebServer& s);
  void handleHead(WebServer& s);
  void handlePut(WebServer& s);
  void handleDelete(WebServer& s);
  void handleMkcol(WebServer& s);
  void handleMove(WebServer& s);
  void handleCopy(WebServer& s);
  void handleLock(WebServer& s);
  void handleUnlock(WebServer& s);

  // Utilities
  String getRequestPath(WebServer& s) const;
  String getDestinationPath(WebServer& s) const;
  void urlEncodePath(const String& path, String& out) const;
  bool isProtectedPath(const String& path) const;
  int getDepth(WebServer& s) const;
  bool getOverwrite(WebServer& s) const;
  void sendPropEntry(WebServer& s, const String& href, bool isDir, size_t size, const String& lastModified) const;
  static String getMimeType(const String& path);
};
