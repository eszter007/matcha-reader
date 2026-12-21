#include <CrossPointSettings.h>
#include <FontInstaller.h>
#include <HalStorage.h>
#include <esp_rom_crc.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <string>

namespace {

constexpr char FONT[] = "/.fonts/Bitter/Bitter_14.cpfont";
constexpr char STAGED[] = "/.fonts/Bitter/Bitter_14.cpfont.part";

// Larger than the checksum's read buffer.
std::string fontBytes(const char fill) { return std::string("CPFONT\0\0", 8) + std::string(300, fill); }

uint32_t crcOf(const std::string& bytes) {
  return esp_rom_crc32_le(0, reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<uint32_t>(bytes.size()));
}

std::string contentOf(const char* path) {
  const auto found = fake::files.find(path);
  return found == fake::files.end() ? "" : std::string(found->second->bytes.begin(), found->second->bytes.end());
}

class FontInstallerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::add(FONT, oldFont);
  }
  void TearDown() override { fake::reset(); }
  // A refused file is gone and the font from before is still there.
  void expectOldFontKept() {
    EXPECT_EQ(contentOf(FONT), oldFont);
    EXPECT_FALSE(Storage.exists(STAGED));
  }

  const std::string oldFont = fontBytes('o');
  const std::string newFont = fontBytes('n');
  SdCardFontRegistry registry;
  FontInstaller installer{registry};
};

TEST_F(FontInstallerTest, GoodDownloadReplacesTheFont) {
  fake::add(STAGED, newFont);
  EXPECT_EQ(installer.installStagedFile(FONT, crcOf(newFont)), FontInstaller::Error::OK);
  EXPECT_EQ(contentOf(FONT), newFont);
  EXPECT_FALSE(Storage.exists(STAGED));
}

TEST_F(FontInstallerTest, WrongChecksumKeepsTheOldFont) {
  fake::add(STAGED, newFont);
  EXPECT_EQ(installer.installStagedFile(FONT, crcOf(newFont) + 1), FontInstaller::Error::CHECKSUM_MISMATCH);
  expectOldFontKept();
}

TEST_F(FontInstallerTest, FileThatIsNoFontKeepsTheOldFont) {
  const std::string page = "<html>Not found</html>";
  fake::add(STAGED, page);
  EXPECT_EQ(installer.installStagedFile(FONT, crcOf(page)), FontInstaller::Error::INVALID_FILE);
  expectOldFontKept();
}

TEST_F(FontInstallerTest, FailedMoveKeepsTheOldFont) {
  fake::add(STAGED, newFont);
  fake::failRename = 1;  // the old font is already set aside, the new one does not move in
  EXPECT_EQ(installer.installStagedFile(FONT, crcOf(newFont)), FontInstaller::Error::SD_WRITE_ERROR);
  EXPECT_TRUE(fake::failureTriggered);
  expectOldFontKept();
}

TEST_F(FontInstallerTest, StuckBackupKeepsTheStagedFileForTheFontScan) {
  fake::files.erase(FONT);
  fake::add("/.fonts/Bitter/Bitter_14.cpfont.bak", oldFont);
  fake::add(STAGED, newFont);
  fake::failRename = 0;
  EXPECT_EQ(installer.installStagedFile(FONT, crcOf(newFont)), FontInstaller::Error::SD_WRITE_ERROR);
  FontInstaller::removeStagedFile(FONT);
  EXPECT_TRUE(SdCardFontRegistry::isReplaceInterrupted(FONT));
}

TEST_F(FontInstallerTest, LeftoverOfALostDownloadIsRemoved) {
  fake::add(STAGED, newFont);
  FontInstaller::removeStagedFile(FONT);
  expectOldFontKept();
}

TEST_F(FontInstallerTest, OnlyAnIdenticalFileIsCurrent) {
  EXPECT_TRUE(FontInstaller::isFileCurrent(FONT, oldFont.size(), crcOf(oldFont)));
  EXPECT_FALSE(FontInstaller::isFileCurrent(FONT, newFont.size(), crcOf(newFont)));
  EXPECT_FALSE(FontInstaller::isFileCurrent(FONT, oldFont.size() + 1, crcOf(oldFont)));
  EXPECT_FALSE(FontInstaller::isFileCurrent("/.fonts/Bitter/Bitter_16.cpfont", oldFont.size(), crcOf(oldFont)));
}

TEST_F(FontInstallerTest, OnlyAnEmptyFamilyDirIsRemoved) {
  installer.removeEmptyFamilyDir("Bitter");
  EXPECT_TRUE(Storage.exists(FONT));

  Storage.mkdir("/.fonts/Lora");
  installer.removeEmptyFamilyDir("Lora");
  EXPECT_FALSE(Storage.exists("/.fonts/Lora"));
  EXPECT_TRUE(Storage.exists("/.fonts"));
}

TEST_F(FontInstallerTest, DeletingAFamilyClearsTheSettingsThatNameIt) {
  snprintf(testSettings.sdFontFamilyName, sizeof(testSettings.sdFontFamilyName), "bitter");
  snprintf(testSettings.uiFontFamilyName, sizeof(testSettings.uiFontFamilyName), "Bitter");
  auto& japanese = testSettings.scriptProfiles[0];
  snprintf(japanese.sdFontFamilyName, sizeof(japanese.sdFontFamilyName), "BITTER");
  testSettings.saveCount = 0;

  EXPECT_EQ(FontInstaller::deleteFamily("Bitter"), FontInstaller::Error::OK);
  EXPECT_FALSE(Storage.exists(FONT));
  EXPECT_STREQ(testSettings.sdFontFamilyName, "");
  EXPECT_STREQ(testSettings.uiFontFamilyName, "");
  EXPECT_STREQ(japanese.sdFontFamilyName, "");
  EXPECT_EQ(testSettings.saveCount, 1);
}

TEST_F(FontInstallerTest, DeletingAFamilyKeepsOtherFontSettings) {
  snprintf(testSettings.sdFontFamilyName, sizeof(testSettings.sdFontFamilyName), "Lora");
  snprintf(testSettings.uiFontFamilyName, sizeof(testSettings.uiFontFamilyName), "Bitter Pro");
  auto& japanese = testSettings.scriptProfiles[0];
  snprintf(japanese.sdFontFamilyName, sizeof(japanese.sdFontFamilyName), "Lora");
  testSettings.saveCount = 0;

  EXPECT_EQ(FontInstaller::deleteFamily("Bitter"), FontInstaller::Error::OK);
  EXPECT_STREQ(testSettings.sdFontFamilyName, "Lora");
  EXPECT_STREQ(testSettings.uiFontFamilyName, "Bitter Pro");
  EXPECT_STREQ(japanese.sdFontFamilyName, "Lora");
  EXPECT_EQ(testSettings.saveCount, 0);
}

TEST_F(FontInstallerTest, AFamilyThatIsAlreadyGoneIsForgottenInTheSettings) {
  snprintf(testSettings.uiFontFamilyName, sizeof(testSettings.uiFontFamilyName), "Lora");
  testSettings.saveCount = 0;

  EXPECT_EQ(FontInstaller::deleteFamily("Lora"), FontInstaller::Error::OK);
  EXPECT_STREQ(testSettings.uiFontFamilyName, "");
  EXPECT_EQ(testSettings.saveCount, 1);
  EXPECT_TRUE(Storage.exists(FONT));
}

}  // namespace
