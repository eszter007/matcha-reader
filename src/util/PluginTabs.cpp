#if CROSSPOINT_DESSEN_APPS
#include "PluginTabs.h"

#include <ArduinoJson.h>
#include <BoardConfig.h>
#include <HalStorage.h>
#include <strings.h>

#include <cstring>

namespace {
constexpr size_t MAX_MANIFEST_SIZE = 8 * 1024;
constexpr const char* NAMES[] = {"insights", "flashcards"};
static_assert(sizeof(NAMES) / sizeof(NAMES[0]) == static_cast<size_t>(plugintabs::Tab::COUNT));

uint8_t installedMask = 0;

bool hasTitle(const JsonDocument& manifest, const char* name) {
  const char* title = manifest["title"] | "";
  return strcasecmp(title, name) == 0;
}

// Whether this board has what the app's manifest asks for.
bool boardRuns(const JsonDocument& manifest) {
  for (JsonVariantConst need : manifest["requires"].as<JsonArrayConst>()) {
    const char* what = need | "";
#ifndef BOARD_HAS_PSRAM
    if (strcmp(what, "psram") == 0) return false;
#endif
    if (strcmp(what, "touch") == 0 && !BoardConfig::hasTouch()) return false;
  }
  return true;
}

// The app for each tab, "" for none. A folder name wins over a title.
void findApps(const std::vector<PluginLocations::Entry>& plugins,
              std::string (&apps)[static_cast<size_t>(plugintabs::Tab::COUNT)]) {
  bool byFolder[static_cast<size_t>(plugintabs::Tab::COUNT)] = {};
  for (const auto& entry : plugins) {
    const std::string appBin = entry.dir + "/app.bin";
    if (!entry.hasManifest || !Storage.exists(appBin.c_str())) continue;
    std::string raw;
    if (!Storage.readFileToString("PTAB", entry.dir + "/manifest.json", MAX_MANIFEST_SIZE, raw)) continue;
    JsonDocument filter;
    filter["title"] = true;
    filter["requires"] = true;
    JsonDocument manifest;
    if (deserializeJson(manifest, raw, DeserializationOption::Filter(filter)) != DeserializationError::Ok) continue;
    if (!boardRuns(manifest)) continue;
    for (size_t i = 0; i < static_cast<size_t>(plugintabs::Tab::COUNT); i++) {
      const bool folder = strcasecmp(entry.name.c_str(), NAMES[i]) == 0;
      if (byFolder[i] || !(folder || (apps[i].empty() && hasTitle(manifest, NAMES[i])))) continue;
      apps[i] = appBin;
      byFolder[i] = folder;
    }
  }
}
}  // namespace

namespace plugintabs {

void refresh(const std::vector<PluginLocations::Entry>& discovered) {
  std::string apps[static_cast<size_t>(Tab::COUNT)];
  findApps(discovered, apps);
  uint8_t mask = 0;
  for (size_t i = 0; i < static_cast<size_t>(Tab::COUNT); i++) {
    if (!apps[i].empty()) mask |= static_cast<uint8_t>(1u << i);
  }
  installedMask = mask;
}

bool installed(const Tab tab) { return installedMask & (1u << static_cast<uint8_t>(tab)); }

std::string appPath(const Tab tab) {
  if (!installed(tab)) return {};
  std::string apps[static_cast<size_t>(Tab::COUNT)];
  findApps(PluginLocations::scanPlugins(), apps);
  return std::move(apps[static_cast<size_t>(tab)]);
}

bool isInsightsPath(const std::string& path) {
  constexpr const char* APP = "/insights/app.bin";
  const size_t length = strlen(APP);
  return path.size() > length && path.compare(path.size() - length, length, APP) == 0 &&
         PluginLocations::isPluginRoot(path.substr(0, path.size() - length));
}

}  // namespace plugintabs

#endif  // CROSSPOINT_DESSEN_APPS
