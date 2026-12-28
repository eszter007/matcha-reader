#include "DevicePagesParser.h"

#include "StatsJson.h"

namespace {
using statsjson::equals;
}

DevicePagesParser::DevicePagesParser(const char* deviceId, const char* document)
    : parser(JsonCallbacks{this, onKey, onString, onNumber, onBool, onNull, onOpen, onClose, onOpen, onClose}),
      deviceId(deviceId),
      document(document) {}

void DevicePagesParser::onKey(void* ctx, const char* k, const size_t len) {
  auto* self = static_cast<DevicePagesParser*>(ctx);
  self->key = Key::NONE;
  if (self->depth == DEVICE_DEPTH && equals(k, len, "device_id")) self->key = Key::DEVICE_ID;
  if (self->depth == DEVICE_DEPTH && equals(k, len, "document")) self->key = Key::DOCUMENT;
  if (self->depth == STATS_DEPTH && self->ownDevice && (!self->document || self->ownDocument) &&
      equals(k, len, "pages")) {
    self->key = Key::PAGES;
  }
}

void DevicePagesParser::onString(void* ctx, const char* value, const size_t len) {
  auto* self = static_cast<DevicePagesParser*>(ctx);
  if (self->key == Key::DEVICE_ID) self->ownDevice = equals(value, len, self->deviceId);
  if (self->key == Key::DOCUMENT) self->ownDocument = self->document && equals(value, len, self->document);
  self->key = Key::NONE;
}

void DevicePagesParser::onNumber(void* ctx, const char* value, const size_t len) {
  auto* self = static_cast<DevicePagesParser*>(ctx);
  if (self->key == Key::PAGES) self->pageCount = statsjson::number(value, len);
  self->key = Key::NONE;
}

void DevicePagesParser::onNull(void* ctx) { static_cast<DevicePagesParser*>(ctx)->key = Key::NONE; }
void DevicePagesParser::onBool(void* ctx, bool) { onNull(ctx); }

void DevicePagesParser::onOpen(void* ctx) {
  auto* self = static_cast<DevicePagesParser*>(ctx);
  self->depth++;
  if (self->depth == DEVICE_DEPTH) self->ownDevice = self->ownDocument = false;
  self->key = Key::NONE;
}

void DevicePagesParser::onClose(void* ctx) {
  auto* self = static_cast<DevicePagesParser*>(ctx);
  if (self->depth > 0 && --self->depth == 0) self->finished = true;
  self->key = Key::NONE;
}
