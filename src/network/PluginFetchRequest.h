#pragma once

#include <ArduinoJson.h>

#include <string>

// A POST /api/fetch body, checked and copied out of its JSON document.
struct PluginFetchRequest {
  static constexpr size_t MAX_SEGMENT_SIZE = 4 * 1024 * 1024;
  // The body stays in DRAM while the session needs its heap: keep it small.
  static constexpr size_t MAX_BODY_SIZE = 4 * 1024;

  std::string url;
  std::string dest;
  std::string method;
  std::string body;
  size_t offset = 0;
  size_t segmentLimit = 0;  // 0 = no limit
  // Only a GET without a body resumes and follows redirects. Any other request
  // is sent once: replaying it could repeat its effect, and its headers must
  // not follow a redirect.
  bool resumable = false;

  // Returns nullptr, or the JSON error to answer 400 with.
  const char* parse(const JsonDocument& req);
};
