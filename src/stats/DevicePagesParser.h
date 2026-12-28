#pragma once

#include <StreamingJsonParser.h>

#include <cstddef>
#include <cstdint>

// Streams GET /api/v1/stats/global or /api/v1/stats/books/{document} and keeps one number: the page turns the
// server holds for one device, and for a book under one document hash (merged copies are listed beside it).
// Relies on the server writing `device_id` and `document` before `stats`.
class DevicePagesParser {
 public:
  // document: nullptr for the overall stats, which name none.
  DevicePagesParser(const char* deviceId, const char* document);
  DevicePagesParser(const DevicePagesParser&) = delete;
  DevicePagesParser& operator=(const DevicePagesParser&) = delete;

  void feed(const char* data, size_t len) { parser.feed(data, len); }
  // The whole answer parsed without error.
  bool complete() const { return finished && !parser.hasError(); }
  // 0 when the server has nothing from the device yet.
  uint32_t pages() const { return pageCount; }

 private:
  enum class Key : uint8_t { NONE, DEVICE_ID, DOCUMENT, PAGES };
  static constexpr uint8_t DEVICE_DEPTH = 3;
  static constexpr uint8_t STATS_DEPTH = 4;

  static void onKey(void* ctx, const char* key, size_t len);
  static void onString(void* ctx, const char* value, size_t len);
  static void onNumber(void* ctx, const char* value, size_t len);
  static void onBool(void* ctx, bool value);
  static void onNull(void* ctx);
  static void onOpen(void* ctx);
  static void onClose(void* ctx);

  StreamingJsonParser parser;
  const char* deviceId;
  const char* document;
  uint8_t depth = 0;
  Key key = Key::NONE;
  bool ownDevice = false;
  bool ownDocument = false;
  bool finished = false;
  uint32_t pageCount = 0;
};
