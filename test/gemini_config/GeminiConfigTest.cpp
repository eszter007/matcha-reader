#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>

#include "util/GeminiConfig.h"

namespace {

const std::string KEY = "/.system/gemini.key";
const std::string OTHER_KEY = "/system/gemini.key";

std::string text(const std::string& path) {
  const auto found = fake::files.find(path);
  return found == fake::files.end() ? "" : std::string(found->second->bytes.begin(), found->second->bytes.end());
}
std::string key() {
  std::string out;
  return gemini::readKey(out) ? out : "";
}
// Whether any file on the card holds `secret`.
bool onCard(const std::string& secret) {
  for (const auto& [path, node] : fake::files) {
    if (text(path).find(secret) != std::string::npos) return true;
  }
  return false;
}

class GeminiConfigTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    Storage.mkdir("/.system");
    Storage.mkdir("/system");
  }
};

TEST_F(GeminiConfigTest, SavesAndRemovesTheKey) {
  EXPECT_FALSE(gemini::hasKey());
  EXPECT_TRUE(gemini::writeKey("  first \n"));
  EXPECT_EQ(text(KEY), "first");
  EXPECT_TRUE(gemini::hasKey());
  EXPECT_TRUE(gemini::writeKey("second"));
  EXPECT_EQ(key(), "second");
  EXPECT_FALSE(onCard("first"));
  EXPECT_TRUE(gemini::writeKey(""));
  EXPECT_FALSE(gemini::hasKey());
  EXPECT_FALSE(onCard("second"));
  EXPECT_TRUE(gemini::writeKey(""));  // nothing to remove
}

TEST_F(GeminiConfigTest, AFailedSaveKeepsTheOldKey) {
  ASSERT_TRUE(gemini::writeKey("first"));
  for (std::string* fault : {&fake::failWritePath, &fake::failClosePath, &fake::failRenameFrom}) {
    *fault = KEY + ".tmp";
    EXPECT_FALSE(gemini::writeKey("second"));
    fault->clear();
    EXPECT_EQ(key(), "first");
    EXPECT_FALSE(onCard("second"));
  }
}

// Power lost between the two renames of a save, or the key file deleted on a computer after a later cut.
TEST_F(GeminiConfigTest, ABackupAloneIsNotReadAsTheKey) {
  fake::add(KEY + ".bak", "first");
  fake::add(KEY + ".tmp", "second");
  EXPECT_FALSE(gemini::hasKey());
  EXPECT_EQ(key(), "");
  EXPECT_TRUE(gemini::writeKey("third"));
  EXPECT_EQ(key(), "third");
  EXPECT_FALSE(onCard("first") || onCard("second"));
}

TEST_F(GeminiConfigTest, RemovesTheKeyFromBothFolders) {
  fake::add(KEY, "first");
  fake::add(OTHER_KEY, "second");
  EXPECT_TRUE(gemini::writeKey(""));
  EXPECT_FALSE(gemini::hasKey());
  EXPECT_FALSE(onCard("first") || onCard("second"));
}

TEST_F(GeminiConfigTest, ARemovedKeyDoesNotComeBackFromLeftovers) {
  for (const std::string& path : {KEY, OTHER_KEY}) {
    for (const bool file : {false, true}) {
      if (file) fake::add(path, "third");
      fake::add(path + ".bak", "first");
      fake::add(path + ".tmp", "second");
      EXPECT_TRUE(gemini::writeKey(""));
      EXPECT_FALSE(gemini::hasKey());
      EXPECT_FALSE(onCard("first") || onCard("second") || onCard("third")) << path;
    }
  }
}

}  // namespace
