#pragma once
#if CROSSPOINT_DESSEN_APPS

#include <cstdint>
#include <string>
#include <vector>

#include "PluginLocations.h"

// Plugin apps that take a place in the tab bar and the home menu. An app is known by its name: the
// plugin folder ("insights"), or else the title in its manifest.json ("Insights", any case), so any
// app with that name can take the place.
namespace plugintabs {

enum class Tab : uint8_t {
  Insights,    // opens instead of the built-in Insights
  Flashcards,  // a tab of its own
  COUNT
};

// Looks for the apps again. PluginEvents calls it whenever it re-reads the installed plugins.
void refresh(const std::vector<PluginLocations::Entry>& discovered);

// Whether the app was there at the last refresh(). Reads no files.
bool installed(Tab tab);

// The app's app.bin, looked up now; "" when it is gone.
std::string appPath(Tab tab);

// Whether `path` is where the Insights app would be: a folder called insights in a plugin root.
bool isInsightsPath(const std::string& path);

}  // namespace plugintabs

#endif  // CROSSPOINT_DESSEN_APPS
