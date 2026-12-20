#include <ArduinoJson.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <cstring>

#include "ChunkedReply.h"
#include "CrossPointWebServer.h"
#include "FontInstaller.h"
#include "SdCardFontSystem.h"
#include "html/FontsPageHtml.generated.h"
#include "util/TaskWatchdog.h"

// --- Font management handlers ---

void CrossPointWebServer::handleFontsPage() const {
  sendStaticContent(server.get(), FontsPageHtml, sizeof(FontsPageHtml), FontsPageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served fonts page");
}

// Adds {name, size} for each family file, in family.files order. The sizes come
// from one listing of the folder holding the files: opening each file by path
// walks the folders again for every file, which is slow with many families.
// Unreadable files report size 0.
static void addFontFiles(const SdCardFontFamilyInfo& family, JsonArray files) {
  // One path buffer on the stack, reused for the entry names below; the folder is a short string.
  char path[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  std::string folder;
  for (const auto& file : family.files) {
    if (!family.filePath(file, path, sizeof(path))) continue;
    char* slash = strrchr(path, '/');
    JsonObject entry = files.add<JsonObject>();
    entry["name"] = slash ? slash + 1 : path;
    entry["size"] = 0;
    if (slash && folder.empty()) folder.assign(path, slash - path);
  }
  if (folder.empty()) return;
  HalFile dir = Storage.open(folder.c_str());
  if (!dir) return;

  char* entryName = path;
  constexpr size_t entryNameSize = sizeof(path);
  size_t found = 0;
  while (found < files.size()) {
    HalFile item = dir.openNextFile();
    if (!item) break;
    if (item.isDirectory()) continue;
    item.getName(entryName, entryNameSize);
    for (JsonObject entry : files) {
      if (strcmp(entry["name"] | "", entryName) == 0) {
        entry["size"] = static_cast<unsigned long>(item.size());
        found++;
        break;
      }
    }
  }
}

void CrossPointWebServer::handleFontList() const {
  // Pick up any uploads/deletes that happened since the last reader load.
  const_cast<SdCardFontSystem&>(sdFontSystem).refreshIfDirty();
  const auto& families = sdFontSystem.registry().getFamilies();

  // Serialize one family at a time: with many families, the whole document plus
  // its serialized copy does not fit in the heap of a DRAM-only board.
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  ChunkedReply reply(*server);
  char head[80];
  // Vector (.ttf/.otf) fonts need PSRAM to stay resident; DRAM-only boards
  // only take pre-rendered .cpfont uploads.
  snprintf(head, sizeof(head), "{\"maxFamilies\":%d,\"vectorFonts\":%s,\"families\":[",
           SdCardFontRegistry::MAX_SD_FAMILIES, HalMemory::getPsramHeap().totalBytes > 0 ? "true" : "false");
  reply.write(head);

  JsonDocument doc;
  for (const auto& family : families) {
    doc.clear();
    doc["name"] = family.name;

    JsonArray sizes = doc["sizes"].to<JsonArray>();
    for (uint8_t s : family.availableSizes()) {
      sizes.add(s);
    }

    addFontFiles(family, doc["files"].to<JsonArray>());

    if (doc.overflowed()) {
      // Leave the JSON unterminated so the page reports a failed load, not a short list.
      LOG_ERR("WEB", "OOM: font list entry");
      reply.end();
      return;
    }
    if (&family != &families.front()) reply.write(',');
    serializeJson(doc, reply);
    yield();
    resetTaskWatchdogIfSubscribed();  // writing a full chunk blocks on the network
  }

  reply.write("]}");
  reply.end();
}

// True if the first bytes of a font file (at least 8) match its type.
static bool hasFontMagic(const uint8_t* data, const bool isVector) {
  if (!isVector) return memcmp(data, "CPFONT\0\0", 8) == 0;
  // sfnt versions: 0x00010000 (TrueType), "OTTO" (CFF), "true" (Apple)
  static constexpr uint8_t kTtfMagic[4] = {0x00, 0x01, 0x00, 0x00};
  return memcmp(data, kTtfMagic, 4) == 0 || memcmp(data, "OTTO", 4) == 0 || memcmp(data, "true", 4) == 0;
}

// Checks the family and file name, then opens the file. fontUpload.valid stays false on refusal.
void CrossPointWebServer::startFontUpload(const HTTPUpload& part) {
  resetTaskWatchdogIfSubscribed();
  String family = server->arg("family");
  fontUpload.file = HalFile();
  fontUpload.familyName.clear();
  fontUpload.filePath.clear();
  fontUpload.valid = false;
  fontUpload.magicChecked = false;
  fontUpload.isVector = false;
  fontUpload.bytesWritten = 0;
  fontUpload.bufferPos = 0;
  fontUpload.buffer.reset();

  if (!FontInstaller::isValidFamilyName(family.c_str())) {
    LOG_ERR("WEB", "Invalid font family name: %s", family.c_str());
    return;
  }

  String filename = part.filename;
  filename.replace(' ', '_');
  // Validate filename: rejects path traversal (../, /, \) and enforces
  // a .cpfont/.ttf/.otf basename of alphanumeric + hyphen + underscore.
  // Without this an attacker could supply
  // "../../.crosspoint/settings.json" as a "filename" and have it written
  // outside the fonts directory. Vector fonts need PSRAM to stay
  // resident, so DRAM-only boards only accept .cpfont.
  const bool psramCapable = HalMemory::getPsramHeap().totalBytes > 0;
  fontUpload.isVector = psramCapable && FontInstaller::isValidVectorFontFilename(filename.c_str());
  if (!fontUpload.isVector && !FontInstaller::isValidCpfontFilename(filename.c_str())) {
    LOG_ERR("WEB", "Invalid font filename: %s", filename.c_str());
    return;
  }

  fontUpload.familyName = family.c_str();

  // Create a temporary FontInstaller for directory creation
  FontInstaller installer(sdFontSystem.registry());
  if (!installer.ensureFamilyDir(family.c_str())) {
    LOG_ERR("WEB", "Failed to create font family dir");
    return;
  }

  fontUpload.buffer = makeUniqueNoThrow<uint8_t[]>(FontUploadState::BUFFER_SIZE);
  if (!fontUpload.buffer) {
    LOG_ERR("WEB", "OOM: font upload buffer");
    return;
  }

  char path[128];
  FontInstaller::buildFontPath(family.c_str(), filename.c_str(), path, sizeof(path));
  fontUpload.filePath = path;

  fontUpload.buffer = makeUniqueNoThrow<uint8_t[]>(FontUploadState::BUFFER_SIZE);
  if (!fontUpload.buffer) {
    LOG_ERR("WEB", "Failed to allocate font upload buffer");
    return;
  }

  if (!Storage.openFileForWrite("WEB", path, fontUpload.file)) {
    LOG_ERR("WEB", "Failed to open font file for write: %s", path);
    fontUpload.buffer.reset();
    return;
  }

  fontUpload.valid = true;
  LOG_DBG("WEB", "Font upload started: %s -> %s", filename.c_str(), path);
}

void CrossPointWebServer::writeFontUpload(const HTTPUpload& part) {
  if (dropUploadIfCancelled() || !fontUpload.valid) return;
  resetTaskWatchdogIfSubscribed();

  // Validate magic bytes on first chunk only
  if (!fontUpload.magicChecked && part.currentSize >= 8) {
    if (!hasFontMagic(part.buf, fontUpload.isVector)) {
      LOG_ERR("WEB", "Invalid font magic bytes");
      fontUpload.valid = false;
      return;
    }
    fontUpload.magicChecked = true;
  }

  // Buffer writes for efficiency
  size_t remaining = part.currentSize;
  const uint8_t* src = part.buf;
  while (remaining > 0) {
    size_t space = FontUploadState::BUFFER_SIZE - fontUpload.bufferPos;
    size_t chunk = (remaining < space) ? remaining : space;
    memcpy(fontUpload.buffer.get() + fontUpload.bufferPos, src, chunk);
    fontUpload.bufferPos += chunk;
    src += chunk;
    remaining -= chunk;

    if (fontUpload.bufferPos >= FontUploadState::BUFFER_SIZE) {
      if (fontUpload.file.write(fontUpload.buffer.get(), fontUpload.bufferPos) != fontUpload.bufferPos) {
        LOG_ERR("WEB", "Font upload write failed: %s", fontUpload.filePath.c_str());
        fontUpload.valid = false;
        return;
      }
      fontUpload.bytesWritten += fontUpload.bufferPos;
      fontUpload.bufferPos = 0;
      resetTaskWatchdogIfSubscribed();
    }
  }
}

void CrossPointWebServer::finishFontUpload() {
  // Flush remaining buffer
  if (fontUpload.valid && fontUpload.bufferPos > 0) {
    if (fontUpload.file.write(fontUpload.buffer.get(), fontUpload.bufferPos) != fontUpload.bufferPos) {
      LOG_ERR("WEB", "Font upload write failed: %s", fontUpload.filePath.c_str());
      fontUpload.valid = false;
    }
    fontUpload.bytesWritten += fontUpload.bufferPos;
    fontUpload.bufferPos = 0;
  }
  if (fontUpload.file.isOpen()) {
    fontUpload.file.close();
  }
  fontUpload.bufferPos = 0;
  fontUpload.buffer.reset();

  if (!fontUpload.valid && !fontUpload.filePath.empty()) {
    Storage.remove(fontUpload.filePath.c_str());
  }
  fontUpload.buffer.reset();

  LOG_DBG("WEB", "Font upload end: valid=%d, %zu bytes", fontUpload.valid, fontUpload.bytesWritten);
}

void CrossPointWebServer::abortFontUpload() {
  fontUpload.bufferPos = 0;
  fontUpload.buffer.reset();
  if (fontUpload.file) {
    fontUpload.file.close();
  }
  if (!fontUpload.filePath.empty()) {
    Storage.remove(fontUpload.filePath.c_str());
  }
  fontUpload.buffer.reset();
  fontUpload.valid = false;
  LOG_DBG("WEB", "Font upload aborted");
}

void CrossPointWebServer::handleFontUploadData() {
  const HTTPUpload& part = server->upload();
  switch (part.status) {
    case UPLOAD_FILE_START:
      startFontUpload(part);
      break;
    case UPLOAD_FILE_WRITE:
      writeFontUpload(part);
      break;
    case UPLOAD_FILE_END:
      finishFontUpload();
      break;
    case UPLOAD_FILE_ABORTED:
      abortFontUpload();
      break;
  }
}

void CrossPointWebServer::handleFontUpload() {
  if (fontUpload.valid) {
    sdFontSystem.markRegistryDirty();
    server->send(200, "application/json", "{\"ok\":true}");
    LOG_DBG("WEB", "Font upload complete: %s", fontUpload.filePath.c_str());
  } else {
    server->send(400, "application/json", "{\"error\":\"Invalid font file\"}");
  }
  fontUpload.valid = false;  // A later POST without a file part must not repeat this result
}

void CrossPointWebServer::handleFontDelete() {
  String body = server->arg("plain");
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);

  if (err || !doc["family"].is<const char*>()) {
    server->send(400, "application/json", "{\"error\":\"Invalid request\"}");
    return;
  }

  const char* familyName = doc["family"];
  FontInstaller installer(sdFontSystem.registry());
  auto result = installer.deleteFamily(familyName);

  if (result == FontInstaller::Error::OK) {
    sdFontSystem.markRegistryDirty();
    server->send(200, "application/json", "{\"ok\":true}");
    LOG_DBG("WEB", "Deleted font family: %s", familyName);
  } else {
    server->send(500, "application/json", "{\"error\":\"Delete failed\"}");
    LOG_ERR("WEB", "Failed to delete font family: %s", familyName);
  }
}
