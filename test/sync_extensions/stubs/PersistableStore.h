#pragma once
#include <ArduinoJson.h>
#include <HalStorage.h>

#include <string>

struct PersistableStoreBase {
  static bool writeDocToFile(const char* path, const JsonDocument& doc) {
    std::string json;
    serializeJson(doc, json);
    fake::add(path, json);
    return true;
  }
  enum class ReadResult : uint8_t { Ok, Missing, Unreadable, Damaged };
  static constexpr size_t READ_FILE_MAX_BYTES = 50000;
  static inline bool cardFails = false;  // a file that is there reads as Unreadable
  static ReadResult readDoc(const char* path, JsonDocument& doc) {
    auto found = fake::files.find(path);
    if (found == fake::files.end()) found = fake::files.find(std::string(path) + ".tmp");
    if (found == fake::files.end()) return ReadResult::Missing;
    if (cardFails) return ReadResult::Unreadable;
    const bool bad =
        static_cast<bool>(deserializeJson(doc, std::string(found->second->bytes.begin(), found->second->bytes.end())));
    return bad ? ReadResult::Damaged : ReadResult::Ok;
  }
  static bool readDocFromFile(const char* path, JsonDocument& doc) { return readDoc(path, doc) == ReadResult::Ok; }
};
