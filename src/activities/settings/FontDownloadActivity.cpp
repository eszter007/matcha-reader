#include "FontDownloadActivity.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>
#include <strings.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "CrossPointSettings.h"
#include "FontManifestReader.h"
#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "SettingsSection.h"
#include "SilentRestart.h"
#include "activities/SuccessAutoClose.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"
#if CROSSPOINT_VECTOR_FONTS
#include "TtfFontCatalogData.h"
#endif

namespace fui = freeink::ui;

namespace {
// Entry gate for the whole manifest screen: the parsed document stays live
// while families_ and its per-family strings and vectors are allocated beside
// it, and the document dominates that peak (27.7KB of JSON at sd-fonts-m1-b4
// parses to roughly 25KB). Require a little over the pair, plus a contiguous
// block for the largest single allocation. Same shape and the same reasoning as
// the styled-definition gate in DictHtmlPages.cpp. Checked before the fetch
// (issue #191: a book open on a large SD-card font can leave too little heap
// for the WiFi/TLS connect itself, which -- like the JSON build below -- runs
// std::string/std::vector growth through the throwing operator new) and, in
// onEnter(), before esp_wifi_init runs at all.
constexpr size_t FONT_SCREEN_MIN_FREE_HEAP = 48 * 1024;
// Kept while the screen is open: the list is parsed again from it after a download.
constexpr const char* MANIFEST_TMP = "/fonts_manifest.tmp";
constexpr size_t FONT_SCREEN_MIN_MAX_ALLOC = 12 * 1024;

// Headroom over the exact bytes the catalog build is about to allocate, checked
// once the document is parsed and its own footprint is already spent. The floor
// above cannot serve here: it covers the whole-screen peak *including* the
// document, so reusing it after the document is resident demands that memory
// twice and refuses a build that needs about 7KB. The manifest grows over
// time -- 27.7KB of JSON at sd-fonts-m1-b4, against the ~17KB this screen was
// first sized for -- so measure the requirement rather than restating it.
constexpr size_t FONT_BUILD_HEADROOM = 12 * 1024;

// Progress-render throttle, matching OpdsBookBrowserActivity. Rendering is not free
// on this path: each repaint allocates while wolfSSL is shrinking and re-growing a
// ~17.7KB TLS record buffer per record, and a repaint that lands in that hole leaves
// the transfer with 35KB free and no block big enough -- the MEMORY_E (-125) seen
// mid-download. Fewer repaints, fewer windows for the collision.
constexpr int DOWNLOAD_PROGRESS_STEP_PERCENT = 5;
constexpr unsigned long DOWNLOAD_PROGRESS_MIN_UPDATE_MS = 5000;
// Holding Confirm this long on a family that is on the card asks to delete it.
constexpr unsigned long DELETE_HOLD_MS = 1000;

#if CROSSPOINT_VECTOR_FONTS
// Room left on the card after a TTF download, for the reader's caches.
constexpr uint64_t TTF_FREE_SPACE_MARGIN = 1024 * 1024;
// Heap block of one row subtitle such as "TTF, any size · 24.0 MB · Simplified Chinese serif".
constexpr size_t ROW_SUBTITLE_BYTES = 96;

// Point size of "<Family>_<size>.cpfont", or 0.
uint8_t cpfontPointSize(const char* fileName) {
  const char* underscore = strrchr(fileName, '_');
  if (!underscore) return 0;
  char* end = nullptr;
  const unsigned long size = strtoul(underscore + 1, &end, 10);
  return end != underscore + 1 && strcasecmp(end, ".cpfont") == 0 && size <= UINT8_MAX ? static_cast<uint8_t>(size) : 0;
}

// Whether a comma-separated tag list such as "japanese,latin" holds `tag`.
bool hasTag(const char* tags, const char* tag) {
  const size_t length = strlen(tag);
  for (const char* p = tags; *p;) {
    const char* end = strchr(p, ',');
    const size_t itemLength = end ? static_cast<size_t>(end - p) : strlen(p);
    if (itemLength == length && strncmp(p, tag, length) == 0) return true;
    if (!end) break;
    p = end + 1;
  }
  return false;
}
#endif
}  // namespace

FontDownloadActivity::FontDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("FontDownload", renderer, mappedInput, /*wantsTouchLongPress=*/true),
      fontInstaller_(sdFontSystem.registry()) {}

void FontDownloadActivity::activateIndex(const int index) {
  switch (state_) {
    case GROUP_LIST:
      app.clearTapFlash();
      enterGroup(index);
      requestUpdate();
      return;
    case FAMILY_LIST:
      nav.selected = index;
      // Activation starts a download or opens the delete prompt; a lingering
      // flash would gray an unrelated row.
      app.clearTapFlash();
      activateSelected();  // ends with requestUpdateAndWait itself
      return;
    case WIFI_SELECTION:
    case LOADING_MANIFEST:
    case DOWNLOADING:
    case COMPLETE:
    case ERROR:
      return;
  }
}

void FontDownloadActivity::onRowLongPress(const int index) {
  // A long touch on a group still opens it.
  if (state_ == GROUP_LIST) {
    activateIndex(index);
    return;
  }
  // The base already moved the selection to the pressed row.
  if (state_ != FAMILY_LIST || !isSelectedFamilyOnCard()) return;
  app.clearTapFlash();
  promptDeleteSelectedFamily();
}

bool FontDownloadActivity::handleButtons() {
  // The hold is consumed on every row, so it never also starts a download.
  if (state_ == FAMILY_LIST && mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, DELETE_HOLD_MS)) {
    if (isSelectedFamilyOnCard()) promptDeleteSelectedFamily();
    return true;
  }
  return UiListActivity::handleButtons();
}

fui::ListNav& FontDownloadActivity::activeNav() { return state_ == GROUP_LIST ? groupNav_ : nav; }

void FontDownloadActivity::onBackButton() {
  if (state_ != FAMILY_LIST || !hasGroupScreen()) {
    finish();
    return;
  }

  closeRouting();
  {
    RenderLock lock(*this);
    state_ = GROUP_LIST;
    rowsDirty_ = true;
  }
  requestUpdate();
}

// --- Lifecycle ---

void FontDownloadActivity::onEnter() {
  UiListActivity::onEnter();

  // Reclaim before the WiFi stack comes up, not after (this screen draws in the
  // built-in UI fonts; ensureLoaded() restores the reader's selection when it
  // resumes). Same ordering as CrossPointWebServerActivity::onEnter().
  //
  // Releasing only the glyph caches is not enough: reached from a book by way of
  // Text Settings, that path leaves ~41KB free where the manifest build needs
  // ~48KB, and the screen refuses itself. The resident SD font families are the
  // rest of the difference, so release those as well.
  {
    RenderLock lock(*this);
    sdFontSystem.releaseAllResidentFonts(renderer);
  }

  // esp_wifi_init claims tens of KB and reports OOM by returning an error that
  // nothing here can act on late: once the heap is drained, the next newlib
  // stdio lock (a single ~80-byte FreeRTOS mutex, taken on any log line) hits
  // the abort() in lock_init_generic and panics the device. The manifest gates
  // below all run after WiFi is already up, so they cannot catch this. Refuse
  // the screen instead, while refusing is still possible.
  std::unique_ptr<WifiSelectionActivity> wifiSelection;
  if (ESP.getFreeHeap() < std::max<size_t>(FONT_SCREEN_MIN_FREE_HEAP, HttpDownloader::MIN_TLS_FREE_HEAP) ||
      ESP.getMaxAllocHeap() < std::max<size_t>(FONT_SCREEN_MIN_MAX_ALLOC, HttpDownloader::MIN_TLS_MAX_ALLOC)) {
    LOG_ERR("FONT", "Low heap before WiFi start (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  } else {
    wifiSelection = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
    if (!wifiSelection) LOG_ERR("FONT", "OOM: Wi-Fi selection");
  }
  if (!wifiSelection) {
    {
      RenderLock lock(*this);
      // Put back what the reclaim above took. Every other exit from this screen
      // brings WiFi up and leaves through onExit()'s silentRestart(), which
      // reloads everything; this refusal does neither, so backing out would
      // otherwise return to Text Settings and the reader with the selected
      // family -- and a Japanese book's companion -- still unloaded.
      sdFontSystem.ensureLoaded(renderer);
      errorMessage_ = tr(STR_LOW_MEMORY_RETRY);
      state_ = ERROR;
    }
    // UiListActivity::onEnter() already requested a render, which may have drawn
    // the empty list before ERROR was set. Ask again so the error screen shows.
    requestUpdate();
    return;
  }

  WiFi.mode(WIFI_STA);
  startActivityForResult(std::move(wifiSelection),
                         [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); });
}

void FontDownloadActivity::onExit() {
  Activity::onExit();
  Storage.remove(MANIFEST_TMP);

  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestartToSettings(static_cast<int>(SettingsSection::Reader));
  }
}

void FontDownloadActivity::onWifiSelectionComplete(const bool success) {
  if (!success) {
    finish();
    return;
  }

  {
    RenderLock lock(*this);
    state_ = LOADING_MANIFEST;
  }
  requestUpdateAndWait();

  // The reader that opened this screen keeps its EPUB, layout and SD-font caches
  // resident underneath (activities are pushed on a stack, not replaced -- see
  // ActivityManager), and the WiFi selection screen just shown may have rendered
  // a CJK SSID and repopulated them further. That is exactly the setup
  // CrossPointWebServerActivity and CalibreConnectActivity already release
  // before their own WiFi-heavy work, for the same reason: reclaim what a
  // Japanese book's SD font caches hold (tens of KB at a large size) before the
  // TLS handshake and manifest build below, both of which run
  // std::string/std::vector growth that aborts on OOM (issue #191). Fonts
  // reload lazily once the reader resumes. Full release, matching onEnter():
  // a CJK SSID reloads the JP fallback family, not just its glyph slabs. Under
  // RenderLock for the same reason onEnter() is: unloading the families retires
  // renderer font registrations the render task walks, so a concurrent update
  // would read them as they are freed.
  {
    RenderLock lock(*this);
    sdFontSystem.releaseAllResidentFonts(renderer);
  }

  if (!fetchAndParseManifest()) {
    // Drop whatever was parsed before the failure: it would otherwise sit in
    // the heap behind the error screen, and leave the retry path pointing at a
    // half-built family table.
    clearManifest();
    {
      RenderLock lock(*this);
      state_ = ERROR;
    }
    return;
  }

  if (!hasGroupScreen()) buildFilteredIndices(0);

  {
    RenderLock lock(*this);
    rowsDirty_ = true;  // families_ just loaded
    if (hasGroupScreen()) {
      groupNav_.reset();
      state_ = GROUP_LIST;
    } else {
      nav.reset();
      state_ = FAMILY_LIST;
    }
  }
}

// --- Manifest fetching ---

void FontDownloadActivity::clearManifest() {
  // Swap rather than clear: clear() keeps the capacity, and this runs to hand
  // the heap back while the error screen is up. Reverse allocation order.
  std::vector<fui::ListItem>().swap(rowItems_);
  std::vector<std::string>().swap(rowLabels_);
  std::vector<int>().swap(filteredIndices_);
  std::vector<ManifestFamily>().swap(families_);
  std::vector<StrRef>().swap(scriptGroupLabels_);
  files_.reset();
  fileEntryCount_ = 0;
  stringArena_.reset();
  arenaUsed_ = 0;
  arenaCapacity_ = 0;
}

bool FontDownloadActivity::internString(const char* text, StrRef& outRef) {
  if (text == nullptr || *text == '\0') {
    outRef = 0;
    return true;
  }
  const size_t length = std::strlen(text) + 1;
  if (arenaUsed_ + length > arenaCapacity_) {
    LOG_ERR("FONT", "Manifest string arena overflow at %u/%u bytes", arenaUsed_, arenaCapacity_);
    return false;
  }
  outRef = arenaUsed_;
  std::memcpy(stringArena_.get() + arenaUsed_, text, length);
  arenaUsed_ = static_cast<uint32_t>(arenaUsed_ + length);
  return true;
}

bool FontDownloadActivity::fetchAndParseManifest() {
  // The reclaim that issue #191 put here now happens in the sole caller, which
  // releases the resident families as well as their glyph slabs and does it
  // under RenderLock. Nothing repopulates either between there and here.

  // Rescan installed families before any TLS or JSON buffers exist. The rescan
  // frees and reallocates every registry entry, which fragments the heap if it
  // runs while the manifest DOM and the catalog arena are live.
  clearManifest();
  sdFontSystem.refreshRegistry();

  // Refuse before even opening the connection: the WiFi/TLS handshake and the
  // manual HTTP client (SecureClient/SecureHttpClient) run their own
  // std::string/std::vector growth with no heap gate of their own. Failing
  // fast here also skips a WiFi/TLS round trip that would only end in the
  // same low-memory error once the build gate below is reached anyway. Uses
  // the stricter of the screen's own floor and the TLS floor, since this one
  // check now covers both the connection and the transfer.
  if (ESP.getFreeHeap() < std::max<size_t>(FONT_SCREEN_MIN_FREE_HEAP, HttpDownloader::MIN_TLS_FREE_HEAP) ||
      ESP.getMaxAllocHeap() < std::max<size_t>(FONT_SCREEN_MIN_MAX_ALLOC, HttpDownloader::MIN_TLS_MAX_ALLOC)) {
    LOG_ERR("FONT", "Low heap before manifest fetch (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    errorMessage_ = tr(STR_LOW_MEMORY_RETRY);
    return false;
  }

  // Download manifest to a temp file on SD card to avoid holding both
  // TLS buffers and the full JSON string in RAM simultaneously.
  auto result = HttpDownloader::downloadToFile(FONT_MANIFEST_URL, MANIFEST_TMP, nullptr);
  if (result != HttpDownloader::OK) {
    LOG_ERR("FONT", "Failed to fetch manifest from %s", FONT_MANIFEST_URL);
    errorMessage_ = tr(STR_FONT_LIST_FETCH_FAILED);
    Storage.remove(MANIFEST_TMP);
    return false;
  }

  // HTTP client is now closed — TLS buffers freed.
  return parseManifestFile();
}

bool FontDownloadActivity::parseManifestFile() {
  HalFile manifestFile;
  if (!Storage.openFileForRead("FONT", MANIFEST_TMP, manifestFile)) {
    LOG_ERR("FONT", "Failed to open temp manifest");
    Storage.remove(MANIFEST_TMP);
    errorMessage_ = tr(STR_FONT_LIST_FETCH_FAILED);
    return false;
  }

  // The file stays until onExit(): restoreCatalog() parses it again after a download.
  return parseManifest(manifestFile);
}

bool FontDownloadActivity::parseManifest(HalFile& manifestFile) {
  FontManifestReader reader(manifestFile);
  JsonDocument doc;
  DeserializationError err;
  {
    JsonDocument filter;
    filter["version"] = true;
    filter["baseUrl"] = true;
    filter["scriptGroups"][0]["tag"] = true;
    filter["scriptGroups"][0]["label"] = true;
    if (filter.overflowed()) {
      LOG_ERR("FONT", "OOM building manifest header filter");
      errorMessage_ = tr(STR_MEMORY_ERROR);
      return false;
    }
    err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
  }
  if (err) {
    LOG_ERR("FONT", "Manifest parse error: %s (%u free, %u max block)", err.c_str(), ESP.getFreeHeap(),
            ESP.getMaxAllocHeap());
    // ArduinoJson reports an exhausted heap as NoMemory rather than aborting, so
    // name it: "invalid manifest" would send the user hunting a server-side fault.
    errorMessage_ = err == DeserializationError::NoMemory ? tr(STR_LOW_MEMORY_RETRY) : tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }

  int version = doc["version"] | 0;
  if (version != FONTS_MANIFEST_VERSION) {
    LOG_ERR("FONT", "Unsupported manifest version: %d", version);
    errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }

  JsonArray groupsArr = doc["scriptGroups"].as<JsonArray>();
  err = reader.locateFamilies();
  if (err) {
    LOG_ERR("FONT", "Cannot locate manifest families: %s", err.c_str());
    errorMessage_ = err == DeserializationError::NoMemory ? tr(STR_MEMORY_ERROR) : tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }
  JsonDocument filter;
  filter["name"] = true;
  filter["description"] = true;
  filter["scripts"] = true;
  filter["files"][0]["name"] = true;
  filter["files"][0]["size"] = true;
  filter["files"][0]["crc32"] = true;
  if (filter.overflowed()) {
    LOG_ERR("FONT", "OOM building manifest family filter");
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }
  size_t familyCount = 0;

  // Size the arena and the file table in one pass so neither reallocates while
  // the catalog is built: a mid-build growth would both fragment the heap and
  // invalidate arena pointers already handed out below. Allocates nothing, so
  // it can run ahead of the gate and tell it what the build actually costs.
  const size_t groupCount = std::min(groupsArr.size(), MAX_SCRIPT_GROUPS);
  size_t arenaBytes = 1;  // leading terminator makes offset 0 the empty string
  size_t manifestFileCount = 0;
  for (size_t groupIndex = 0; groupIndex < groupCount; groupIndex++) {
    arenaBytes += std::strlen(groupsArr[groupIndex]["label"] | "") + 1;
  }
  JsonDocument entry;
  const auto readFamily = [&] {
    err = reader.nextFamily(entry, filter);
    if (err) {
      LOG_ERR("FONT", "Manifest family parse error: %s", err.c_str());
      errorMessage_ = err == DeserializationError::NoMemory ? tr(STR_MEMORY_ERROR) : tr(STR_INVALID_FONT_MANIFEST);
    }
    return !err && !entry.isNull();
  };
  while (readFamily()) {
    JsonObject fObj = entry.as<JsonObject>();
    // List actions carry a signed 16-bit row index, including the two bulk actions.
    if (++familyCount > INT16_MAX - 1) {
      LOG_ERR("FONT", "Too many manifest families");
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    arenaBytes += std::strlen(fObj["name"] | "") + 1;
    arenaBytes += std::strlen(fObj["description"] | "") + 1;
    for (JsonObject fileObj : fObj["files"].as<JsonArray>()) {
      arenaBytes += std::strlen(fileObj["name"] | "") + 1;
      manifestFileCount++;
    }
  }
  if (err) return false;
  // Rows the manifest does not list; an upper bound, since some may share a manifest name.
  size_t fileCapacity = manifestFileCount;
#if CROSSPOINT_VECTOR_FONTS
  size_t extraFiles = 0;
  const size_t tableCount = familyCount + countExtraFamilies(arenaBytes, extraFiles);
  fileCapacity += extraFiles;
#else
  const size_t tableCount = familyCount;
#endif

  // Release the previous catalog before measuring, so a retry is judged on the
  // heap the build will really see rather than on one still holding the state
  // it is about to replace.
  clearManifest();

  // Everything below builds std::string/std::vector members while the parsed
  // document stays live. Those allocations go through the throwing operator new,
  // which under -fno-exceptions calls abort() instead of returning null, so
  // exhausting the heap here panics to the boot screen instead of reporting a
  // failure. Refuse up front, while refusing is still possible -- against what
  // this manifest costs, since the document's share is already spent.
  // Every allocation this function makes that scales with the manifest, so the
  // check keeps matching as the manifest grows. The row caches count too: they
  // are reserved at the end of this function, while the document is still live.
  // sizeof the element types rather than constants, so the arithmetic follows
  // the structs.
  const size_t rowCapacity = std::max(tableCount + 2, groupCount + 1);
  const size_t fileTableBytes = fileCapacity * sizeof(ManifestFile);
  const size_t familyTableBytes = tableCount * sizeof(ManifestFamily);
  const size_t groupLabelBytes = groupCount * sizeof(StrRef);
  const size_t filteredIndexBytes = tableCount * sizeof(int);
  const size_t rowLabelBytes = rowCapacity * sizeof(decltype(rowLabels_)::value_type);
  const size_t rowItemBytes = rowCapacity * sizeof(decltype(rowItems_)::value_type);
  size_t buildBytes = arenaBytes + fileTableBytes + familyTableBytes + groupLabelBytes + filteredIndexBytes +
                      rowLabelBytes + rowItemBytes;
#if CROSSPOINT_VECTOR_FONTS
  // Each row subtitle ("TTF, any size · 9.1 MB · ...") is a string of its own on the heap.
  buildBytes += rowCapacity * ROW_SUBTITLE_BYTES;
#endif
  // The largest single block decides whether a fragmented heap can serve the
  // build at all, however much total free it reports.
  const size_t largestBlock = std::max(
      {arenaBytes, fileTableBytes, familyTableBytes, groupLabelBytes, filteredIndexBytes, rowLabelBytes, rowItemBytes});
  if (ESP.getFreeHeap() < buildBytes + FONT_BUILD_HEADROOM || ESP.getMaxAllocHeap() < largestBlock) {
    LOG_ERR("FONT", "Low heap for manifest build (%u free, %u max block; need %zu + %zu headroom, %zu block)",
            ESP.getFreeHeap(), ESP.getMaxAllocHeap(), buildBytes, FONT_BUILD_HEADROOM, largestBlock);
    errorMessage_ = tr(STR_LOW_MEMORY_RETRY);
    return false;
  }

  baseUrl_ = doc["baseUrl"] | "";
  downloadUrl_.reserve(baseUrl_.size() + 128);

  stringArena_ = makeUniqueNoThrow<char[]>(arenaBytes);
  if (!stringArena_) {
    LOG_ERR("FONT", "OOM: %zu byte string arena", arenaBytes);
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }
  stringArena_[0] = '\0';
  arenaUsed_ = 1;
  arenaCapacity_ = static_cast<uint32_t>(arenaBytes);
  files_ = makeUniqueNoThrow<ManifestFile[]>(fileCapacity);
  if (!files_) {
    LOG_ERR("FONT", "OOM: %zu manifest file entries", fileCapacity);
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }

  // With exceptions disabled, vector::reserve aborts on OOM. Check each block
  // against the heap left by the preceding reservations.
  const auto reserveRows = [this](auto& rows, size_t count) {
    if (count <= rows.capacity()) return true;
    const size_t bytes = count * sizeof(rows[0]);
    if (HalMemory::getDefaultHeap().largestBlockBytes < bytes) {
      LOG_ERR("FONT", "OOM: %zu byte manifest table", bytes);
      errorMessage_ = tr(STR_MEMORY_ERROR);
      return false;
    }
    rows.reserve(count);
    return true;
  };
  if (!reserveRows(scriptGroupLabels_, groupCount)) return false;
  if (groupsArr.size() > MAX_SCRIPT_GROUPS) {
    LOG_ERR("FONT", "Manifest declares more than %zu script groups; extra groups ignored", MAX_SCRIPT_GROUPS);
  }
  for (size_t groupIndex = 0; groupIndex < groupCount; groupIndex++) {
    JsonObject groupObj = groupsArr[groupIndex].as<JsonObject>();
    const char* tag = groupObj["tag"] | "";
    const char* label = groupObj["label"] | "";
    if (*tag == '\0' || *label == '\0') {
      LOG_ERR("FONT", "Malformed script group at index %zu", groupIndex);
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    StrRef labelRef = 0;
    if (!internString(label, labelRef)) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    scriptGroupLabels_.push_back(labelRef);
  }

  if (!reserveRows(families_, tableCount) || !reserveRows(filteredIndices_, tableCount)) return false;

  if (!reader.rewindFamilies()) {
    LOG_ERR("FONT", "Cannot rewind manifest families");
    errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }
  while (readFamily()) {
    JsonObject fObj = entry.as<JsonObject>();
    if (families_.size() == familyCount) {
      LOG_ERR("FONT", "Manifest family count changed while reading");
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    ManifestFamily family;
    if (!internString(fObj["name"] | "", family.name) || !internString(fObj["description"] | "", family.description)) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }

    for (JsonVariant script : fObj["scripts"].as<JsonArray>()) {
      const char* familyTag = script.as<const char*>();
      if (!familyTag) continue;
      for (size_t groupIndex = 0; groupIndex < scriptGroupLabels_.size(); groupIndex++) {
        JsonObject groupObj = groupsArr[groupIndex].as<JsonObject>();
        const char* groupTag = groupObj["tag"] | "";
        if (std::strcmp(familyTag, groupTag) == 0) {
          family.scriptMask |= uint32_t{1} << groupIndex;
          break;
        }
      }
    }

    family.fileStart = fileEntryCount_;
    for (JsonObject fileObj : fObj["files"].as<JsonArray>()) {
      ManifestFile file;
      if (!internString(fileObj["name"] | "", file.name)) {
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      file.size = fileObj["size"] | 0u;
#if CROSSPOINT_VECTOR_FONTS
      if (const uint8_t pt = cpfontPointSize(str(file.name))) {
        family.minPt = family.minPt == 0 ? pt : std::min(family.minPt, pt);
        family.maxPt = std::max(family.maxPt, pt);
      }
#endif

      if (!fileObj["crc32"].is<uint32_t>()) {
        LOG_ERR("FONT", "Malformed manifest file entry: missing or invalid crc32 for %s", str(file.name));
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      file.crc32 = fileObj["crc32"].as<uint32_t>();

      family.totalSize += file.size;
      if (fileEntryCount_ >= manifestFileCount) {
        LOG_ERR("FONT", "Manifest file count changed while reading");
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      files_[fileEntryCount_++] = file;
    }
    family.fileCount = fileEntryCount_ - family.fileStart;

    family.installed = fontInstaller_.isFamilyInstalled(str(family.name));

    family.hasUpdate = family.installed && hasMissingOrChangedFile(family);

    families_.push_back(family);
  }

  if (err) return false;
#if CROSSPOINT_VECTOR_FONTS
  const char* groupTags[MAX_SCRIPT_GROUPS] = {};
  for (size_t groupIndex = 0; groupIndex < scriptGroupLabels_.size(); groupIndex++) {
    groupTags[groupIndex] = groupsArr[groupIndex]["tag"] | "";
  }
  if (!appendExtraFamilies(groupTags, scriptGroupLabels_.size(), fileCapacity)) return false;
#endif

  // rowCapacity is the figure the gate above budgeted for.
  if (!reserveRows(rowLabels_, rowCapacity) || !reserveRows(rowItems_, rowCapacity)) return false;

  LOG_DBG("FONT", "Manifest loaded: %zu families, %zu script groups", families_.size(), scriptGroupLabels_.size());
  return true;
}

// --- Download ---

void FontDownloadActivity::downloadAll() {
  cancelRequested_ = false;
  for (const int familyIndex : filteredIndices_) {
    if (families_[familyIndex].installed || !inBulkActions(families_[familyIndex])) continue;
    downloadFamily(families_[familyIndex]);
    if (state_ == ERROR || cancelRequested_) return;
  }

  {
    RenderLock lock(*this);
    state_ = COMPLETE;
    completeAt_ = millis();
  }
}

void FontDownloadActivity::updateAll() {
  cancelRequested_ = false;
  for (const int familyIndex : filteredIndices_) {
    if (!families_[familyIndex].hasUpdate || !inBulkActions(families_[familyIndex])) continue;
    downloadFamily(families_[familyIndex]);
    if (state_ == ERROR || cancelRequested_) return;
  }

  {
    RenderLock lock(*this);
    state_ = COMPLETE;
    completeAt_ = millis();
  }
}

bool FontDownloadActivity::showDownloadAllRow() const {
  for (const int familyIndex : filteredIndices_) {
    if (!families_[familyIndex].installed && inBulkActions(families_[familyIndex])) return true;
  }
  return false;
}

bool FontDownloadActivity::showUpdateAllRow() const {
  for (const int familyIndex : filteredIndices_) {
    if (families_[familyIndex].hasUpdate && inBulkActions(families_[familyIndex])) return true;
  }
  return false;
}

int FontDownloadActivity::specialRowCount() const {
  return (showDownloadAllRow() ? 1 : 0) + (showUpdateAllRow() ? 1 : 0);
}

bool FontDownloadActivity::isDownloadAllRow(int index) const { return showDownloadAllRow() && index == 0; }

bool FontDownloadActivity::isUpdateAllRow(int index) const {
  return showUpdateAllRow() && index == (showDownloadAllRow() ? 1 : 0);
}

int FontDownloadActivity::listItemCount() const {
  return filteredIndices_.empty() ? 0 : static_cast<int>(filteredIndices_.size()) + specialRowCount();
}

int FontDownloadActivity::listCount() const {
  switch (state_) {
    case GROUP_LIST:
      return groupListItemCount();
    case FAMILY_LIST:
      return listItemCount();
    case WIFI_SELECTION:
    case LOADING_MANIFEST:
    case DOWNLOADING:
    case COMPLETE:
    case ERROR:
      return 0;
  }
  return 0;
}

int FontDownloadActivity::familyIndexFromList(const int listIndex) const {
  const int filteredIndex = listIndex - specialRowCount();
  if (filteredIndex < 0 || filteredIndex >= static_cast<int>(filteredIndices_.size())) return -1;
  return filteredIndices_[filteredIndex];
}

int FontDownloadActivity::groupMemberCount(const int scriptGroupIndex) const {
  if (scriptGroupIndex < 0 || scriptGroupIndex >= static_cast<int>(scriptGroupLabels_.size())) return 0;
  const uint32_t groupBit = uint32_t{1} << scriptGroupIndex;
  int count = 0;
  for (const auto& family : families_) {
    if (family.scriptMask & groupBit) count++;
  }
  return count;
}

void FontDownloadActivity::buildFilteredIndices(const int groupListIndex) {
  filteredIndices_.clear();
  filteredIndices_.reserve(families_.size());
  if (groupListIndex <= 0) {
    for (int familyIndex = 0; familyIndex < static_cast<int>(families_.size()); familyIndex++) {
      filteredIndices_.push_back(familyIndex);
    }
    return;
  }

  const uint32_t groupBit = uint32_t{1} << (groupListIndex - 1);
  for (int familyIndex = 0; familyIndex < static_cast<int>(families_.size()); familyIndex++) {
    if (families_[familyIndex].scriptMask & groupBit) filteredIndices_.push_back(familyIndex);
  }
}

void FontDownloadActivity::enterGroup(const int groupListIndex) {
  closeRouting();
  groupListIndex_ = groupListIndex;
  buildFilteredIndices(groupListIndex);
  {
    RenderLock lock(*this);
    nav.reset();
    state_ = FAMILY_LIST;
    rowsDirty_ = true;
  }
}

size_t FontDownloadActivity::totalDownloadSize() const {
  size_t total = 0;
  for (const int familyIndex : filteredIndices_) {
    const auto& family = families_[familyIndex];
    if (!family.installed && inBulkActions(family)) total += family.totalSize;
  }
  return total;
}

size_t FontDownloadActivity::totalUpdateSize() const {
  size_t total = 0;
  for (const int familyIndex : filteredIndices_) {
    const auto& family = families_[familyIndex];
    if (family.hasUpdate && inBulkActions(family)) total += family.totalSize;
  }
  return total;
}

// Compares sizes, not checksums: a rebuilt font has another size in practice.
bool FontDownloadActivity::hasMissingOrChangedFile(const ManifestFamily& family) const {
  for (uint32_t i = 0; i < family.fileCount; i++) {
    const ManifestFile& file = files_[family.fileStart + i];
    char path[128];
    FontInstaller::buildFontPath(str(family.name), str(file.name), path, sizeof(path));
    HalFile f;
    if (!Storage.openFileForRead("FONT", path, f) || f.fileSize() != file.size) return true;
  }
  return false;
}

void FontDownloadActivity::rereadFamilyFromCard(ManifestFamily& family) {
  sdFontSystem.refreshRegistry();
  family.installed = fontInstaller_.isFamilyInstalled(str(family.name));
  family.hasUpdate = family.installed && hasMissingOrChangedFile(family);
  if (!family.installed) fontInstaller_.removeEmptyFamilyDir(str(family.name));
}

void FontDownloadActivity::suspendFontsForMutation(const char* familyName) {
  if (fontsSuspended_ || (strcasecmp(familyName, SETTINGS.uiFontFamilyName) != 0 &&
                          strcasecmp(familyName, SETTINGS.sdFontFamilyName) != 0))
    return;
  RenderLock lock(*this);
  sdFontSystem.releaseForStorage(renderer);
  fontsSuspended_ = true;
}

void FontDownloadActivity::downloadFamily(ManifestFamily& family) {
  {
    RenderLock lock(*this);
    state_ = DOWNLOADING;
    downloadingFamilyIndex_ = static_cast<int>(&family - families_.data());
    fileProgress_ = 0;
    fileTotal_ = 0;
    cancelRequested_ = false;
    goHomeRequested_ = false;
  }
  requestUpdateAndWait();

  // Rebuildable SD-font caches (glyph/kern arenas, CJK fallback tables) can
  // hold tens of KB the TLS session needs; release them up front rather than
  // starving the transfer. They repopulate on demand after the download. Under
  // RenderLock like the other release sites: the slabs it frees are the ones the
  // render task reads, and the progress callback below renders as the body
  // streams.
  {
    RenderLock lock(*this);
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->releaseAllFontMemory();
      LOG_DBG("FONT", "Free heap after SD font cache release: %u bytes", ESP.getFreeHeap());
    }
  }
  suspendFontsForMutation(str(family.name));

  // Check before touching the family directory so a failed update leaves the
  // installed family unchanged.
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("FONT", "Low heap for download (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    RenderLock lock(*this);
    state_ = ERROR;
    errorMessage_ = tr(STR_LOW_MEMORY_RETRY);
    return;
  }

#if CROSSPOINT_VECTOR_FONTS
  uint64_t neededBytes = 0;
  uint64_t freeBytes = 0;
  if (family.ttfIndex >= 0 && !hasRoomFor(family, neededBytes, freeBytes)) {
    // "Not enough space on the SD card" / "24.0 MB needed, 3.1 MB free"
    char amounts[96];
    snprintf(amounts, sizeof(amounts), tr(STR_SPACE_NEEDED_FREE), formatSize(static_cast<size_t>(neededBytes)).c_str(),
             formatSize(static_cast<size_t>(freeBytes)).c_str());
    RenderLock lock(*this);
    state_ = ERROR;
    errorMessage_ = std::string(tr(STR_DICT_NO_SPACE)) + "\n" + amounts;
    return;
  }
#endif

  if (!fontInstaller_.ensureFamilyDir(str(family.name))) {
    RenderLock lock(*this);
    state_ = ERROR;
    errorMessage_ = tr(STR_DICT_WRITE_FAILED);
    return;
  }

  const size_t firstFileIndex = currentFileIndex_;
  for (uint32_t i = 0; i < family.fileCount; i++) {
    const ManifestFile& manifestFile = files_[family.fileStart + i];
    const char* fileName = str(manifestFile.name);
    const uint32_t fileSize = manifestFile.size;
#if CROSSPOINT_VECTOR_FONTS
    const ttf_catalog::File* ttfFile = manifestFile.ttfFile >= 0 ? &ttf_catalog::FILES[manifestFile.ttfFile] : nullptr;
#endif
    char destPath[128];
    FontInstaller::buildFontPath(str(family.name), fileName, destPath, sizeof(destPath));

    // A retry or an update downloads only the files that are missing or different. A TTF
    // file gets its name only after its SHA-256 matched, so its size is enough: hashing it
    // again would read megabytes.
    bool current = false;
    if (family.installed) {
#if CROSSPOINT_VECTOR_FONTS
      if (ttfFile) {
        HalFile f;
        current = Storage.openFileForRead("FONT", destPath, f) && f.fileSize() == fileSize;
      } else
#endif
      {
        current = FontInstaller::isFileCurrent(destPath, fileSize, manifestFile.crc32);
      }
    }
    if (current) {
      currentFileIndex_++;
      continue;
    }

    {
      RenderLock lock(*this);
      fileProgress_ = 0;
      fileTotal_ = fileSize;
    }
    requestUpdateAndWait();

    // Checked under this name first, so a bad file never replaces a working one.
    const std::string stagedPath = std::string(destPath) + ".part";
    FontInstaller::removeStagedFile(destPath);
#if CROSSPOINT_VECTOR_FONTS
    if (ttfFile) {
      downloadUrl_.assign(ttf_catalog::URL_PREFIX).append(ttf_catalog::COMMIT).append("/ofl/").append(ttfFile->source);
    } else
#endif
    {
      downloadUrl_.assign(baseUrl_).append(fileName);
    }

    const HttpDownloader::BodyObserver* observer = nullptr;
#if CROSSPOINT_VECTOR_FONTS
    // A TTF file is hashed while it arrives: reading 25 MB back from the card would hold the
    // screen at 100% for seconds.
    std::unique_ptr<FontInstaller::DownloadDigest> digest;
    HttpDownloader::BodyObserver hashObserver;
    if (ttfFile) {
      digest = makeUniqueNoThrow<FontInstaller::DownloadDigest>();
      if (!digest) {
        LOG_ERR("FONT", "OOM: download digest");
        rereadFamilyFromCard(family);
        RenderLock lock(*this);
        currentFileIndex_ = firstFileIndex;
        state_ = ERROR;
        errorMessage_ = tr(STR_MEMORY_ERROR);
        return;
      }
      hashObserver = digest->observer();
      observer = &hashObserver;
    }
#endif

    int lastRenderedPercent = -1;
    unsigned long lastProgressUpdateMs = 0;
    auto result = HttpDownloader::downloadToFile(
        downloadUrl_, stagedPath,
        [this, &lastRenderedPercent, &lastProgressUpdateMs](size_t downloaded, size_t total) {
          fileProgress_ = downloaded;
          fileTotal_ = total;
          mappedInput.update(true);
          if (mappedInput.isPressed(MappedInputManager::Button::Back) ||
              mappedInput.wasPressed(MappedInputManager::Button::Back)) {
            cancelRequested_ = true;
          }
          // Home cancels immediately; other configured actions are deferred to
          // the next main-loop pass by the transfer input pump.
          if (mappedInput.wasHomeGesture()) {
            cancelRequested_ = true;
            goHomeRequested_ = true;
          }
          // Input above is pumped every chunk so Back/Home stay responsive; only the
          // repaint is throttled.
          const int percent = total > 0 ? static_cast<int>(static_cast<uint64_t>(downloaded) * 100 / total) : 0;
          const unsigned long now = millis();
          if (percent >= 100 || lastRenderedPercent < 0 ||
              percent >= lastRenderedPercent + DOWNLOAD_PROGRESS_STEP_PERCENT ||
              now - lastProgressUpdateMs >= DOWNLOAD_PROGRESS_MIN_UPDATE_MS) {
            lastRenderedPercent = percent;
            lastProgressUpdateMs = now;
            requestUpdate(true);
          }
        },
        // Redirects stay on HTTPS: CRC32 (below) catches transmission errors
        // but not a deliberate substitution by an on-path attacker, who could
        // serve a malicious .cpfont over a downgraded HTTP hop with a forged
        // CRC32 to match. HAVE_MAX_FRAGMENT's 2KB TLS records already remove
        // most of the second TLS session's heap cost, so the C3 doesn't need
        // the HTTP downgrade to stay out of MEMORY_E territory here.
        &cancelRequested_, "", "", /*headers=*/{}, /*downgradeRedirectsToHttp=*/false, observer);

    if (result == HttpDownloader::ABORTED) {
      rereadFamilyFromCard(family);
      if (goHomeRequested_) {
        onGoHome();
        return;
      }
      {
        RenderLock lock(*this);
        state_ = FAMILY_LIST;
        rowsDirty_ = true;  // installed/hasUpdate just changed above
      }
      return;
    }

    // A damaged or wrong file is a failed download to the user; the log names the reason.
    const char* failure = nullptr;
    if (result != HttpDownloader::OK) {
      LOG_ERR("FONT", "Download failed: %s (%d)", fileName, result);
      failure = tr(STR_DOWNLOAD_FAILED);
    } else {
      FontInstaller::Error installed;
#if CROSSPOINT_VECTOR_FONTS
      if (ttfFile) {
        uint8_t actual[32] = {};
        digest->finish(actual);
        installed = fontInstaller_.installStagedHashedFile(destPath, ttfFile->size, ttfFile->sha256, actual,
                                                           FontInstaller::isValidVectorFontFilename(ttfFile->saveAs));
      } else
#endif
      {
        installed = fontInstaller_.installStagedFile(destPath, manifestFile.crc32);
      }
      switch (installed) {
        case FontInstaller::Error::OK:
          break;
        case FontInstaller::Error::SD_WRITE_ERROR:
          failure = tr(STR_DICT_WRITE_FAILED);
          break;
        case FontInstaller::Error::CHECKSUM_MISMATCH:
        case FontInstaller::Error::INVALID_FILE:
        case FontInstaller::Error::INVALID_FAMILY_NAME:
        case FontInstaller::Error::MAX_FAMILIES_REACHED:
          failure = tr(STR_DOWNLOAD_FAILED);
          break;
      }
    }
    if (failure) {
      rereadFamilyFromCard(family);
      RenderLock lock(*this);
      currentFileIndex_ = firstFileIndex;  // Retry counts the family's files again
      state_ = ERROR;
      errorMessage_ = std::string(failure) + "\n" + fileName;
      return;
    }
    LOG_DBG("FONT", "Downloaded %s (size=%u)", fileName, fileSize);
    currentFileIndex_++;
  }

  sdFontSystem.refreshRegistry();
  family.installed = true;
  family.hasUpdate = false;

  {
    RenderLock lock(*this);
    state_ = COMPLETE;
    completeAt_ = millis();
  }
}

#if CROSSPOINT_VECTOR_FONTS
bool FontDownloadActivity::isDeletable(const ManifestFamily& family) const {
  // deleteFamily() removes folders with a plain name only; a loose file goes by its own path.
  if (family.cardOnly && !family.loose && !FontInstaller::isValidFamilyName(str(family.name))) return false;
  return family.installed;
}

size_t FontDownloadActivity::countExtraFamilies(size_t& arenaBytes, size_t& fileCount) const {
  size_t count = 0;
  for (const auto& family : ttf_catalog::FAMILIES) {
    arenaBytes += std::strlen(family.name) + 1 + std::strlen(family.description) + 1;
    for (uint32_t f = 0; f < family.fileCount; f++) {
      arenaBytes += std::strlen(ttf_catalog::FILES[family.firstFile + f].saveAs) + 1;
    }
    fileCount += family.fileCount;
    count++;
  }
  for (const auto& family : sdFontSystem.registry().getFamilies()) {
    arenaBytes += family.name.size() + 1;
    count++;
  }
  return count;
}

bool FontDownloadActivity::findFamilyByName(const char* name) const {
  // Exact, like SdCardFontRegistry::findFamily(), which decides the installed state.
  return std::any_of(families_.begin(), families_.end(),
                     [&](const ManifestFamily& family) { return std::strcmp(str(family.name), name) == 0; });
}

bool FontDownloadActivity::appendExtraFamilies(const char* const* groupTags, const size_t groupCount,
                                               const size_t fileCapacity) {
  const size_t manifestFamilies = families_.size();
  const auto add = [this](ManifestFamily& family) {
    // Within the capacity reserved by parseManifest(), so the table never reallocates.
    if (families_.size() >= families_.capacity()) {
      LOG_ERR("FONT", "Font table full");
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    families_.push_back(family);
    return true;
  };

  for (size_t i = 0; i < std::size(ttf_catalog::FAMILIES); i++) {
    const auto& entry = ttf_catalog::FAMILIES[i];
    if (findFamilyByName(entry.name)) continue;
    ManifestFamily family;
    if (!internString(entry.name, family.name) || !internString(entry.description, family.description)) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    family.ttfIndex = static_cast<int16_t>(i);
    family.vector = true;
    for (size_t groupIndex = 0; groupIndex < groupCount; groupIndex++) {
      if (hasTag(entry.scripts, groupTags[groupIndex])) family.scriptMask |= uint32_t{1} << groupIndex;
    }
    if (fileEntryCount_ + entry.fileCount > fileCapacity) {
      LOG_ERR("FONT", "Font file table full");
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    family.fileStart = fileEntryCount_;
    family.fileCount = entry.fileCount;
    for (uint32_t f = 0; f < entry.fileCount; f++) {
      const auto& catalogFile = ttf_catalog::FILES[entry.firstFile + f];
      ManifestFile file;
      if (!internString(catalogFile.saveAs, file.name)) {
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      file.size = catalogFile.size;
      file.ttfFile = static_cast<int16_t>(entry.firstFile + f);
      files_[fileEntryCount_++] = file;
      family.totalSize += file.size;
    }
    family.installed = fontInstaller_.isFamilyInstalled(entry.name);
    family.hasUpdate = family.installed && hasMissingOrChangedFile(family);
    if (!add(family)) return false;
  }

  for (const auto& onCard : sdFontSystem.registry().getFamilies()) {
    if (findFamilyByName(onCard.name.c_str())) continue;
    ManifestFamily family;
    if (!internString(onCard.name.c_str(), family.name)) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    family.cardOnly = true;
    family.installed = true;
    family.loose = onCard.loose;
    family.vector = onCard.vector;
    for (const auto& file : onCard.files) {
      if (file.pointSize == 0) continue;
      family.minPt = family.minPt == 0 ? file.pointSize : std::min(family.minPt, file.pointSize);
      family.maxPt = std::max(family.maxPt, file.pointSize);
    }
    if (!add(family)) return false;
  }

  // The manifest keeps its own order; the added rows follow it.
  std::sort(
      families_.begin() + static_cast<std::ptrdiff_t>(manifestFamilies), families_.end(),
      [this](const ManifestFamily& a, const ManifestFamily& b) { return std::strcmp(str(a.name), str(b.name)) < 0; });
  return true;
}

bool FontDownloadActivity::hasRoomFor(const ManifestFamily& family, uint64_t& needed, uint64_t& freeBytes) const {
  needed = TTF_FREE_SPACE_MARGIN;
  for (uint32_t i = 0; i < family.fileCount; i++) {
    const ManifestFile& file = files_[family.fileStart + i];
    char path[128];
    FontInstaller::buildFontPath(str(family.name), str(file.name), path, sizeof(path));
    HalFile f;
    if (!Storage.openFileForRead("FONT", path, f) || f.fileSize() != file.size) needed += file.size;
  }
  uint64_t used = 0;
  // Unknown free space does not block the download: the write fails cleanly if the card fills.
  if (!Storage.sdUsedBytes(used)) return true;
  const uint64_t total = Storage.sdTotalBytes();
  freeBytes = used < total ? total - used : 0;
  if (freeBytes >= needed) return true;
  LOG_ERR("FONT", "Not enough space for %s: %llu free, %llu needed", str(family.name),
          static_cast<unsigned long long>(freeBytes), static_cast<unsigned long long>(needed));
  return false;
}

void FontDownloadActivity::formatTag(const ManifestFamily& family, std::string& out) const {
  if (family.vector) {
    out = tr(STR_FONT_FORMAT_TTF);
    return;
  }
  out = tr(STR_FONT_FORMAT_CPFONT);
  if (family.minPt == 0) return;
  char sizes[24];
  if (family.minPt == family.maxPt) {
    snprintf(sizes, sizeof(sizes), ", %u pt", family.minPt);
  } else {
    snprintf(sizes, sizeof(sizes), ", %u-%u pt", family.minPt, family.maxPt);
  }
  out += sizes;
}
#endif

void FontDownloadActivity::promptDeleteSelectedFamily() {
  const int pendingDeleteFamilyIndex = familyIndexFromList(nav.selected);
  if (pendingDeleteFamilyIndex < 0 || pendingDeleteFamilyIndex >= static_cast<int>(families_.size()) ||
      !isDeletable(families_[pendingDeleteFamilyIndex])) {
    return;
  }

  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE),
                                                              str(families_[pendingDeleteFamilyIndex].name));
  if (!confirmation) {
    LOG_ERR("FONT", "OOM: delete confirmation");
    return;
  }
  startActivityForResult(std::move(confirmation),
                         [this](const ActivityResult& result) { onDeleteConfirmationResult(result); });
}

void FontDownloadActivity::onDeleteConfirmationResult(const ActivityResult& result) {
  if (result.isCancelled) {
    requestUpdate();
    return;
  }

  const int familyIndex = familyIndexFromList(nav.selected);
  if (familyIndex < 0) {
    requestUpdate();
    return;
  }
  auto& family = families_[familyIndex];

  const char* familyName = str(family.name);
  suspendFontsForMutation(familyName);
#if CROSSPOINT_VECTOR_FONTS
  const bool loose = family.loose;
  auto deleted = loose ? fontInstaller_.deleteLooseFont(familyName) : fontInstaller_.deleteFamily(familyName);
#else
  constexpr bool loose = false;
  auto deleted = fontInstaller_.deleteFamily(familyName);
#endif
  if (deleted != FontInstaller::Error::OK && !loose) {
    rereadFamilyFromCard(family);  // some files may be gone
    // No font left, so the folder went too: delete again to forget the family in the settings.
    if (!family.installed) deleted = fontInstaller_.deleteFamily(familyName);
  }
  if (deleted != FontInstaller::Error::OK) {
    RenderLock lock(*this);
    state_ = ERROR;
    deleteFailed_ = true;
    errorMessage_ = tr(STR_DICT_WRITE_FAILED);
  } else {
    sdFontSystem.refreshRegistry();
    family.installed = false;
    family.hasUpdate = false;
    // Unlike the other family_ mutations, this one stays in FAMILY_LIST (no
    // state_ transition to hang the rebuild off), so it must set the flag
    // directly.
    rowsDirty_ = true;
#if CROSSPOINT_VECTOR_FONTS
    // No catalog offers it again: build the list without its row.
    if (family.cardOnly) {
      selectedBeforeTrim_ = nav.selected;
      restoreCatalog();
    }
#endif
  }

  requestUpdate();
}

bool FontDownloadActivity::isSelectedFamilyOnCard() const {
  if (isDownloadAllRow(nav.selected) || isUpdateAllRow(nav.selected)) return false;
  if (nav.selected < specialRowCount() || nav.selected >= listItemCount()) return false;
  return isDeletable(families_[familyIndexFromList(nav.selected)]);
}

bool FontDownloadActivity::isSelectedFamilyDeletable() const {
  return isSelectedFamilyOnCard() && !families_[familyIndexFromList(nav.selected)].hasUpdate;
}

void FontDownloadActivity::trimCatalogTo(const std::vector<int>& familyIndices) {
  // A TLS record needs a ~20KB contiguous block, and the catalog, its rows and the strings they
  // point at are spread through the heap the parse left behind: on the X4 they cut the largest
  // block from 43KB to 19KB. Keep only the families being fetched, built into fresh small blocks,
  // and free everything else. If even those cannot be allocated, keep the full catalog.
  size_t arenaBytes = 1;
  size_t fileCount = 0;
  for (const int familyIndex : familyIndices) {
    const ManifestFamily& family = families_[familyIndex];
    arenaBytes += std::strlen(str(family.name)) + 1 + std::strlen(str(family.description)) + 1;
    for (uint32_t i = 0; i < family.fileCount; i++) {
      arenaBytes += std::strlen(str(files_[family.fileStart + i].name)) + 1;
    }
    fileCount += family.fileCount;
  }
  auto arena = makeUniqueNoThrow<char[]>(arenaBytes);
  auto files = makeUniqueNoThrow<ManifestFile[]>(fileCount);
  auto families = makeUniqueNoThrow<ManifestFamily[]>(familyIndices.size());
  if (!arena || !files || !families) {
    LOG_ERR("FONT", "OOM: %zu byte download list, keeping the full catalog", arenaBytes);
    return;
  }

  uint32_t used = 1;
  arena[0] = '\0';
  const auto copy = [&](const StrRef ref) -> StrRef {
    const char* text = str(ref);
    if (*text == '\0') return 0;
    const StrRef out = used;
    const size_t length = std::strlen(text) + 1;
    std::memcpy(arena.get() + used, text, length);
    used = static_cast<uint32_t>(used + length);
    return out;
  };
  uint32_t fileEntry = 0;
  for (size_t i = 0; i < familyIndices.size(); i++) {
    ManifestFamily family = families_[familyIndices[i]];
    const uint32_t oldStart = family.fileStart;
    family.name = copy(family.name);
    family.description = copy(family.description);
    family.fileStart = fileEntry;
    for (uint32_t f = 0; f < family.fileCount; f++) {
      ManifestFile file = files_[oldStart + f];
      file.name = copy(file.name);
      files[fileEntry++] = file;
    }
    families[i] = family;
  }

  {
    RenderLock lock(*this);
    selectedBeforeTrim_ = nav.selected;
    std::vector<std::string>().swap(rowLabels_);
    std::vector<fui::ListItem>().swap(rowItems_);
    rowsDirty_ = true;
    clearManifest();
    stringArena_ = std::move(arena);
    arenaUsed_ = used;
    arenaCapacity_ = static_cast<uint32_t>(arenaBytes);
    files_ = std::move(files);
    fileEntryCount_ = fileEntry;
    families_.reserve(familyIndices.size());
    filteredIndices_.reserve(familyIndices.size());
    for (size_t i = 0; i < familyIndices.size(); i++) {
      families_.push_back(families[i]);
      filteredIndices_.push_back(static_cast<int>(i));
    }
    catalogTrimmed_ = true;
  }
  LOG_DBG("FONT", "Heap for download: %u free, %u max block", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
}

void FontDownloadActivity::restoreCatalog() {
  catalogTrimmed_ = false;
  {
    RenderLock lock(*this);
    clearManifest();
    std::vector<std::string>().swap(rowLabels_);
    std::vector<fui::ListItem>().swap(rowItems_);
  }
  if (!parseManifestFile()) {
    clearManifest();
    RenderLock lock(*this);
    state_ = ERROR;
    downloadingFamilyIndex_ = -1;
    return;
  }
  buildFilteredIndices(hasGroupScreen() ? groupListIndex_ : 0);
  RenderLock lock(*this);
  nav.selected = std::min(selectedBeforeTrim_, std::max(0, listItemCount() - 1));
  rowsDirty_ = true;
}

void FontDownloadActivity::activateSelected() {
  if (filteredIndices_.empty()) return;
  if (isDownloadAllRow(nav.selected) || isUpdateAllRow(nav.selected)) {
    const bool update = isUpdateAllRow(nav.selected);
    currentFileIndex_ = 0;
    currentFileTotal_ = 0;
    {
      // Scoped: freed before the transfer, whose TLS record needs the heap in one piece.
      std::vector<int> selected;
      selected.reserve(filteredIndices_.size());
      for (const int familyIndex : filteredIndices_) {
        const auto& family = families_[familyIndex];
        if (inBulkActions(family) && (update ? family.hasUpdate : !family.installed)) {
          currentFileTotal_ += family.fileCount;
          selected.push_back(familyIndex);
        }
      }
      trimCatalogTo(selected);
    }
    if (update) {
      updateAll();
    } else {
      downloadAll();
    }
  } else {
    // The special rows disappear when a download starts, so a stale selection
    // can map past the family table.
    const int familyIndex = familyIndexFromList(nav.selected);
    if (familyIndex < 0 || familyIndex >= static_cast<int>(families_.size())) return;
    auto& family = families_[familyIndex];
    if (!family.installed || family.hasUpdate) {
      currentFileIndex_ = 0;
      currentFileTotal_ = family.fileCount;
      trimCatalogTo({familyIndex});
      downloadFamily(families_[catalogTrimmed_ ? 0 : familyIndex]);
    } else {
      promptDeleteSelectedFamily();
      return;
    }
  }
  requestUpdateAndWait();
}

void FontDownloadActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // Content below the GUI.drawHeader band, above the button hints.
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(UITheme::gapBelowHeader()));

  if (state_ == FAMILY_LIST && filteredIndices_.empty()) {
    screen.centeredText(tr(STR_NO_FONTS_AVAILABLE), screen.theme().bodyText);
    return;
  }

  if (rowsDirty_) {
    rebuildRowItems();
    rowsDirty_ = false;
  }

  fui::ListProps props;
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;  // physical buttons stay in loop()
  props.valueInset = 8;                                     // air between the status and the row edge
  syncListViewport(screen, props);
  screen.list(props);
}

void FontDownloadActivity::rebuildRowItems() {
  switch (state_) {
    case GROUP_LIST:
      rebuildGroupRowItems();
      return;
    case FAMILY_LIST:
      rebuildFamilyRowItems();
      return;
    case WIFI_SELECTION:
    case LOADING_MANIFEST:
    case DOWNLOADING:
    case COMPLETE:
    case ERROR:
      rowLabels_.clear();
      rowItems_.clear();
      return;
  }
}

void FontDownloadActivity::rebuildGroupRowItems() {
  const int listSize = groupListItemCount();
  rowLabels_.assign(listSize, std::string());
  rowItems_.clear();
  rowItems_.reserve(listSize);
  for (int rowIndex = 0; rowIndex < listSize; rowIndex++) {
    fui::ListItem item;
    item.label = rowIndex == 0 ? tr(STR_ALL_FONTS) : str(scriptGroupLabels_[rowIndex - 1]);
    const int memberCount = rowIndex == 0 ? static_cast<int>(families_.size()) : groupMemberCount(rowIndex - 1);
    rowLabels_[rowIndex] = std::to_string(memberCount);
    item.value = rowLabels_[rowIndex].c_str();
    item.actionValue = static_cast<int16_t>(rowIndex);
    rowItems_.push_back(item);
  }
}

void FontDownloadActivity::rebuildFamilyRowItems() {
  const int listSize = listItemCount();
  rowLabels_.assign(listSize, std::string());
  rowItems_.clear();
  rowItems_.reserve(listSize);
  for (int i = 0; i < listSize; i++) {
    fui::ListItem item;
    if (isDownloadAllRow(i)) {
      rowLabels_[i] = std::string(tr(STR_DOWNLOAD_ALL)) + " (" + formatSize(totalDownloadSize()) + ")";
      item.label = rowLabels_[i].c_str();
    } else if (isUpdateAllRow(i)) {
      rowLabels_[i] = std::string(tr(STR_UPDATE_ALL)) + " (" + formatSize(totalUpdateSize()) + ")";
      item.label = rowLabels_[i].c_str();
    } else {
      const auto& family = families_[familyIndexFromList(i)];
      item.label = str(family.name);
#if CROSSPOINT_VECTOR_FONTS
      // "TTF, any size · 9.1 MB · Japanese gothic (sans)": the size only before a download.
      formatTag(family, rowLabels_[i]);
      if (!family.installed && family.totalSize > 0) rowLabels_[i].append(" · ").append(formatSize(family.totalSize));
      if (family.description != 0) rowLabels_[i].append(" · ").append(str(family.description));
      item.subtitle = rowLabels_[i].c_str();
#else
      if (family.description != 0) item.subtitle = str(family.description);
#endif
      if (family.hasUpdate) {
        item.value = tr(STR_UPDATE_AVAILABLE);
      } else if (family.installed) {
        item.value = tr(STR_INSTALLED);
      }
    }
    item.actionValue = static_cast<int16_t>(i);
    rowItems_.push_back(item);
  }
}

// --- Input handling ---

bool FontDownloadActivity::handleCustomInput() {
  if (catalogTrimmed_ && state_ == FAMILY_LIST) {
    restoreCatalog();
    requestUpdate();
    return true;
  }
  if (state_ == GROUP_LIST || state_ == FAMILY_LIST) {
    // The base list protocol (Back/Confirm, touch routing, swipe scroll,
    // button navigation) handles both list states.
    return false;
  }

  if (state_ == COMPLETE) {
    int x = 0;
    int y = 0;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y) ||
        successScreenExpired(completeAt_)) {
      {
        RenderLock lock(*this);
        state_ = FAMILY_LIST;
        rowsDirty_ = true;  // the completed download changed installed/hasUpdate
      }
      requestUpdate();
    }
  } else if (state_ == ERROR) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      {
        RenderLock lock(*this);
        state_ = FAMILY_LIST;
        deleteFailed_ = false;
        rowsDirty_ = true;  // the failed download or delete changed installed/hasUpdate
      }
      requestUpdate();
    } else if (!deleteFailed_) {
      int x = 0;
      int y = 0;
      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
        if (downloadingFamilyIndex_ >= 0 && downloadingFamilyIndex_ < static_cast<int>(families_.size())) {
          downloadFamily(families_[downloadingFamilyIndex_]);
          requestUpdateAndWait();
          return true;
        }
        onWifiSelectionComplete(true);
        requestUpdate();
      }
    }
  }

  return true;
}

// --- Rendering ---

std::string FontDownloadActivity::formatSize(size_t bytes) {
  char buf[32];
  if (bytes >= 1024 * 1024) {
    snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024) {
    snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    snprintf(buf, sizeof(buf), "%zu B", bytes);
  }
  return buf;
}

void FontDownloadActivity::drawChrome() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();

  const char* headerSubtitle = nullptr;
  if (state_ == FAMILY_LIST && hasGroupScreen()) {
    const int scriptGroupIndex = groupNav_.selected - 1;
    headerSubtitle = scriptGroupIndex >= 0 && scriptGroupIndex < static_cast<int>(scriptGroupLabels_.size())
                         ? str(scriptGroupLabels_[scriptGroupIndex])
                         : tr(STR_ALL_FONTS);
  }
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_FONT_BROWSER),
                 headerSubtitle);
}

void FontDownloadActivity::drawFooter() {
  if (state_ == GROUP_LIST) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == FAMILY_LIST) {
    const bool hasVisibleFamilies = !filteredIndices_.empty();
    const char* confirmLabel = !hasVisibleFamilies            ? ""
                               : isSelectedFamilyDeletable()  ? tr(STR_DELETE)
                               : isUpdateAllRow(nav.selected) ? tr(STR_UPDATE)
                                                              : tr(STR_INSTALL);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, hasVisibleFamilies ? tr(STR_DIR_UP) : "",
                                              hasVisibleFamilies ? tr(STR_DIR_DOWN) : "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
}

void FontDownloadActivity::render(RenderLock&& lock) {
  if (state_ == GROUP_LIST || state_ == FAMILY_LIST) {
    UiListActivity::render(std::move(lock));
    return;
  }

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const auto lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const auto centerY = (pageHeight - lineHeight) / 2;
  // Each file starts with a synchronous zero-progress frame containing its name and controls.
  const bool progressOnly = state_ == DOWNLOADING && fileProgress_ > 0;
  const int barY = centerY + metrics.verticalSpacing;
  const int barHeight = metrics.progressBarHeight + BaseTheme::PROGRESS_LABEL_GAP + lineHeight;
  if (progressOnly) {
    renderer.fillRect(0, barY, pageWidth, barHeight, false);
  } else {
    renderer.clearScreen();
    drawChrome();
  }

  if (state_ == LOADING_MANIFEST) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_LOADING_FONT_LIST));
  } else if (state_ == DOWNLOADING) {
    if (!progressOnly) {
      const auto& family = families_[downloadingFamilyIndex_];

      std::string statusText = std::string(tr(STR_DOWNLOADING)) + " " + str(family.name) + " (" +
                               std::to_string(currentFileIndex_ + 1) + "/" + std::to_string(currentFileTotal_) + ")";
      renderer.drawCenteredText(UI_10_FONT_ID, centerY - lineHeight, statusText.c_str());
    }

    float progress = 0;
    if (fileTotal_ > 0) {
      progress = static_cast<float>(fileProgress_) / static_cast<float>(fileTotal_);
    }

    GUI.drawProgressBar(
        renderer,
        Rect{metrics.contentSidePadding, barY, pageWidth - metrics.contentSidePadding * 2, metrics.progressBarHeight},
        static_cast<int>(progress * 100), 100);
    if (progressOnly) {
      renderer.displayWindow(0, barY, pageWidth, barHeight);
      return;
    }

    const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == COMPLETE) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_FONT_INSTALLED), true, EpdFontFamily::BOLD);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == ERROR) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY - lineHeight,
                              deleteFailed_ ? tr(STR_DELETE) : tr(STR_FONT_INSTALL_FAILED), true, EpdFontFamily::BOLD);
    if (!errorMessage_.empty()) {
      // A download error names the file on a second line: a translated reason and a long file name
      // do not fit on one.
      const size_t split = errorMessage_.find('\n');
      const int messageY = centerY + metrics.verticalSpacing;
      renderer.drawCenteredText(UI_10_FONT_ID, messageY, errorMessage_.substr(0, split).c_str());
      if (split != std::string::npos) {
        renderer.drawCenteredText(UI_10_FONT_ID, messageY + lineHeight, errorMessage_.c_str() + split + 1);
      }
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), deleteFailed_ ? "" : tr(STR_RETRY), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  renderer.displayBuffer();
}
