#include "PluginFetchRequest.h"

#include <algorithm>
#include <cctype>

#include "ProtectedPaths.h"

const char* PluginFetchRequest::parse(const JsonDocument& req) {
  url = req["url"] | "";
  dest = req["dest"] | "";
  offset = req["offset"] | 0;
  segmentLimit = req["maxBytes"] | 0;
  if (segmentLimit > MAX_SEGMENT_SIZE) segmentLimit = MAX_SEGMENT_SIZE;
  if (url.empty() || !protectedpaths::isPluginPath(dest)) return "{\"error\":\"bad url/dest\"}";

  const JsonVariantConst methodField = req["method"];
  if (!methodField.isNull() && !methodField.is<const char*>()) return "{\"error\":\"method must be a string\"}";
  method = methodField | "GET";
  std::transform(method.begin(), method.end(), method.begin(),
                 [](unsigned char c) { return static_cast<char>(toupper(c)); });
  // HEAD would wait for a body that never comes; other verbs are not plugin downloads.
  if (method != "GET" && method != "POST" && method != "PUT" && method != "PATCH" && method != "DELETE") {
    return "{\"error\":\"unsupported method\"}";
  }

  const JsonVariantConst bodyField = req["body"];
  if (!bodyField.isNull() && !bodyField.is<const char*>()) return "{\"error\":\"body must be a string\"}";
  // JsonString keeps the decoded length, so a \u0000 in the body is sent too.
  const JsonString rawBody = bodyField.as<JsonString>();
  if (rawBody.size() > MAX_BODY_SIZE) return "{\"error\":\"body over 4KB\"}";  // checked before copying
  if (!rawBody.isNull()) body.assign(rawBody.c_str(), rawBody.size());

  resumable = method == "GET" && body.empty();
  if (!resumable && (offset != 0 || segmentLimit != 0)) {
    return "{\"error\":\"offset and maxBytes need a GET without a body\"}";
  }
  return nullptr;
}
