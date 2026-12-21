#include <ArduinoJson.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>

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
#if CROSSPOINT_VECTOR_FONTS
  bool first = true;
#endif
  for (const auto& family : families) {
#if CROSSPOINT_VECTOR_FONTS
    if (family.builtin) continue;  // in the firmware, not on the card
#endif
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
#if CROSSPOINT_VECTOR_FONTS
    if (!first) reply.write(',');
    first = false;
#else
    if (&family != &families.front()) reply.write(',');
#endif
    serializeJson(doc, reply);
    yield();
    resetTaskWatchdogIfSubscribed();  // writing a full chunk blocks on the network
  }

  reply.write("]}");
  reply.end();
}

// Checks the family and file name, then opens the file. The upload stays inactive on refusal.
void CrossPointWebServer::startFontUpload(const HTTPUpload& part) {
  fontUpload.abort();
  fontUploadError = NO_FONT_FILE;
  String family = server->arg("family");

  if (!FontInstaller::isValidFamilyName(family.c_str())) {
    LOG_ERR("WEB", "Invalid font family name: %s", family.c_str());
    fontUploadError = "Invalid family name";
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
  const bool isVector = psramCapable && FontInstaller::isValidVectorFontFilename(filename.c_str());
  if (!isVector && !FontInstaller::isValidCpfontFilename(filename.c_str())) {
    LOG_ERR("WEB", "Invalid font filename: %s", filename.c_str());
    fontUploadError = "Invalid file name or type";
    return;
  }

  // Create a temporary FontInstaller for directory creation
  FontInstaller installer(sdFontSystem.registry());
  if (!installer.ensureFamilyDir(family.c_str())) {
    LOG_ERR("WEB", "Failed to create font family dir");
    fontUploadError = FontUpload::CARD_ERROR;
    return;
  }

  char path[128];
  FontInstaller::buildFontPath(family.c_str(), filename.c_str(), path, sizeof(path));
  if (!fontUpload.begin(path, isVector)) {
    fontUploadError = fontUpload.error();
    return;
  }
  LOG_DBG("WEB", "Font upload started: %s -> %s", filename.c_str(), path);
}

void CrossPointWebServer::handleFontUploadData() {
  resetTaskWatchdogIfSubscribed();
  const HTTPUpload& part = server->upload();
  switch (part.status) {
    case UPLOAD_FILE_START:
      startFontUpload(part);
      break;
    case UPLOAD_FILE_WRITE:
      if (!dropUploadIfCancelled() && fontUpload.active() && !fontUpload.write(part.buf, part.currentSize)) {
        fontUploadError = fontUpload.error();
      }
      break;
    case UPLOAD_FILE_END:
      // A cancel on the last chunk drops its data and the client, so the file is not complete.
      if (!server->client().connected()) {
        fontUpload.abort();
        break;
      }
      // Inactive after a refusal, which has set its own error.
      if (fontUpload.active()) fontUploadError = fontUpload.finish() ? nullptr : fontUpload.error();
      // Not in handleFontUpload(): it does not run if the client leaves before the answer.
      if (!fontUploadError) sdFontSystem.markRegistryDirty();
      LOG_DBG("WEB", "Font upload end: %s", fontUploadError ? fontUploadError : "ok");
      break;
    case UPLOAD_FILE_ABORTED:
      fontUpload.abort();
      fontUploadError = NO_FONT_FILE;
      LOG_DBG("WEB", "Font upload aborted");
      break;
  }
  resetTaskWatchdogIfSubscribed();
}

void CrossPointWebServer::handleFontUpload() {
  if (!fontUploadError) {
    server->send(200, "application/json", "{\"ok\":true}");
  } else {
    char reply[96];
    snprintf(reply, sizeof(reply), "{\"error\":\"%s\"}", fontUploadError);
    server->send(400, "application/json", reply);
  }
  fontUploadError = NO_FONT_FILE;  // A later POST without a file part must not repeat this result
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
