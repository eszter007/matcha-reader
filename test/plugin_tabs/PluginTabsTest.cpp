#include <BoardConfig.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "util/PluginTabs.h"

namespace PluginLocations {
std::vector<Entry> entries;
std::vector<Entry> scanPlugins() { return entries; }
}  // namespace PluginLocations

namespace {
using plugintabs::Tab;

class PluginTabs : public testing::Test {
 protected:
  void SetUp() override {
    Storage.files.clear();
    PluginLocations::entries.clear();
    refresh();
  }
  static void add(const std::string& folder, const std::string& manifest, const bool app = true) {
    const std::string dir = "/plugins/" + folder;
    PluginLocations::entries.push_back({folder, dir, false, false, true});
    Storage.files[dir + "/manifest.json"] = manifest;
    if (app) Storage.files[dir + "/app.bin"] = "x";
  }
  static void refresh() { plugintabs::refresh(PluginLocations::entries); }
};

TEST_F(PluginTabs, NothingInstalled) {
  EXPECT_FALSE(plugintabs::installed(Tab::Insights));
  EXPECT_FALSE(plugintabs::installed(Tab::Flashcards));
  EXPECT_EQ(plugintabs::appPath(Tab::Insights), "");
}

TEST_F(PluginTabs, FoundByFolder) {
  add("Insights", R"({"title":"Reading numbers"})");
  refresh();
  EXPECT_EQ(plugintabs::appPath(Tab::Insights), "/plugins/Insights/app.bin");
  EXPECT_FALSE(plugintabs::installed(Tab::Flashcards));
}

TEST_F(PluginTabs, FoundByTitle) {
  add("mystats", R"({"title":"INSIGHTS"})");
  refresh();
  EXPECT_EQ(plugintabs::appPath(Tab::Insights), "/plugins/mystats/app.bin");
}

TEST_F(PluginTabs, FolderWinsOverTitleInAnyOrder) {
  add("mystats", R"({"title":"Insights"})");
  add("insights", R"({"title":"Other"})");
  add("zstats", R"({"title":"Insights"})");
  refresh();
  EXPECT_EQ(plugintabs::appPath(Tab::Insights), "/plugins/insights/app.bin");
}

TEST_F(PluginTabs, PluginWithoutAnAppIsNoTab) {
  add("insights", R"({"title":"Insights"})", false);
  refresh();
  EXPECT_FALSE(plugintabs::installed(Tab::Insights));
}

// The test builds without BOARD_HAS_PSRAM.
TEST_F(PluginTabs, AppThatNeedsPsramIsLeftOut) {
  add("flashcards", R"({"title":"Flashcards","requires":["psram"]})");
  refresh();
  EXPECT_FALSE(plugintabs::installed(Tab::Flashcards));
}

TEST_F(PluginTabs, AppThatNeedsTouchIsLeftOutWithoutIt) {
  add("insights", R"({"title":"Insights","requires":["touch"]})");
  refresh();
  EXPECT_TRUE(plugintabs::installed(Tab::Insights));
  BoardConfig::touch = false;
  refresh();
  BoardConfig::touch = true;
  EXPECT_FALSE(plugintabs::installed(Tab::Insights));
}

TEST_F(PluginTabs, AppRemovedSinceTheRefreshHasNoPath) {
  add("flashcards", R"({"title":"Flashcards"})");
  refresh();
  EXPECT_TRUE(plugintabs::installed(Tab::Flashcards));
  PluginLocations::entries.clear();
  EXPECT_EQ(plugintabs::appPath(Tab::Flashcards), "");
}
TEST(PluginTabsPath, InsightsPathInAnyPluginRoot) {
  EXPECT_TRUE(plugintabs::isInsightsPath("/plugins/insights/app.bin"));
  EXPECT_TRUE(plugintabs::isInsightsPath("/.crosspoint/plugins/insights/app.bin"));
  EXPECT_FALSE(plugintabs::isInsightsPath("/plugins/ticket/app.bin"));
  EXPECT_FALSE(plugintabs::isInsightsPath("/books/insights/app.bin"));
  EXPECT_FALSE(plugintabs::isInsightsPath("/insights/app.bin"));
}

}  // namespace
