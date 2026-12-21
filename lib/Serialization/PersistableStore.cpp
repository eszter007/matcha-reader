#include "PersistableStore.h"

#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>

namespace {
// The file's size, or SIZE_MAX when it cannot be opened.
size_t sizeOf(const char* path) {
  HalFile file;
  return Storage.openFileForRead("PERSIST", path, file) ? file.size() : SIZE_MAX;
}

// Whether the card read the folder that holds path, or the nearest folder above it that exists. A card
// error makes every file look missing too. The root counts only when it lists an entry: opening it reads
// nothing.
bool folderAnswers(const char* path) {
  std::string folder(path);
  for (size_t slash = folder.find_last_of('/'); slash != std::string::npos && slash > 0;
       slash = folder.find_last_of('/')) {
    folder.resize(slash);
    HalFile dir = Storage.open(folder.c_str());
    if (dir && dir.isDirectory()) return true;
  }
  HalFile root = Storage.open("/");
  return root && root.openNextFile();
}
}  // namespace

bool PersistableStoreBase::writeDocToFile(const char* path, const JsonDocument& doc) {
  // ArduinoJson does not fail when its pool runs out of heap: it sets overflowed() and silently
  // drops every key that did not fit. Writing that document replaces a complete file with a
  // truncated one, and each missing key then loads back as its default -- a setting that "reverts"
  // with nothing in the log. Keep the previous file instead; a later save can retry.
  if (doc.overflowed()) {
    LOG_ERR("PERSIST", "Document for %s overflowed on low heap; keeping the previous file", path);
    return false;
  }
  Storage.mkdir("/.crosspoint");
  String json;
  serializeJson(doc, json);
  // A String that cannot grow stops short without an error, and the short document would replace
  // a complete file. Write only what serialized in full.
  if (json.length() != measureJson(doc)) {
    LOG_ERR("PERSIST", "Serializing %s fell short on low heap; keeping the previous file", path);
    return false;
  }
  if (!Storage.writeFile(path, json)) {
    LOG_ERR("PERSIST", "Failed to write %s", path);
    return false;
  }
  return true;
}

PersistableStoreBase::ReadResult PersistableStoreBase::readDoc(const char* path, JsonDocument& doc) {
  const char* readPath = path;
  const char* filePath = path;  // the file readFile(readPath) reads
  String other;
  if (!Storage.exists(path)) {
    // writeFile() moves <path> to <path>.bak and renames a complete <path>.tmp into place. A stop
    // between the two leaves the new copy; when only the .bak is left, readFile(path) reads it.
    other = String(path) + ".tmp";
    if (Storage.exists(other.c_str())) {
      LOG_INF("PERSIST", "Recovering %s from %s", path, other.c_str());
      readPath = filePath = other.c_str();
    } else {
      other = String(path) + ".bak";
      if (!Storage.exists(other.c_str())) {
        if (folderAnswers(path)) return ReadResult::Missing;  // Expected on first boot -- not an error.
        LOG_ERR("PERSIST", "Cannot tell whether %s exists: its folder does not read", path);
        return ReadResult::Unreadable;
      }
      filePath = other.c_str();
    }
  }
  const String json = Storage.readFile(readPath);
  if (json.isEmpty()) {
    // readFile() returns nothing for an empty file, one over its size limit, low heap and a card error.
    const size_t size = sizeOf(filePath);
    LOG_ERR("PERSIST", "Failed to read %s (empty)", path);
    return size == 0 || (size != SIZE_MAX && size > READ_FILE_MAX_BYTES) ? ReadResult::Damaged : ReadResult::Unreadable;
  }
  auto error = deserializeJson(doc, json);
  if (error) {
    LOG_ERR("PERSIST", "JSON parse error in %s: %s", path, error.c_str());
    // Text cut short by a card error does not parse either, but reads whole the next time.
    if (error == DeserializationError::NoMemory || json.length() != sizeOf(filePath)) {
      return ReadResult::Unreadable;
    }
    return ReadResult::Damaged;
  }
  return ReadResult::Ok;
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool& needsResave) {
  bool valid = false;
  return extractPassword(doc, needsResave, std::numeric_limits<size_t>::max(), valid);
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool& needsResave, const size_t maxLength,
                                                  bool& valid) {
  valid = true;
  bool ok = false;
  bool tooLong = false;
  std::string pass = obfuscation::deobfuscateFromBase64(doc["password_obf"] | "", maxLength, &ok, &tooLong);
  if (tooLong) {
    valid = false;
    return "";
  }
  if (!ok) {
    // Deobfuscation failed — fall back to legacy plaintext password.
    const char* legacyPassword = doc["password"] | "";
    const size_t legacyLength = strlen(legacyPassword);
    if (legacyLength > maxLength) {
      valid = false;
      return "";
    }
    pass.assign(legacyPassword, legacyLength);
    if (!pass.empty()) needsResave = true;
  }
  // A successfully decoded empty string is a legitimate value; preserve as-is.
  return pass;
}
