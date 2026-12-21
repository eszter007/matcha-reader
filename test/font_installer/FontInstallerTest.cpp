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
  snprintf(SETTINGS.sdFontFamilyName, sizeof(SETTINGS.sdFontFamilyName), "bitter");
  snprintf(SETTINGS.uiFontFamilyName, sizeof(SETTINGS.uiFontFamilyName), "Bitter");
  auto& japanese = SETTINGS.scriptTextProfiles[0];
  snprintf(japanese.sdFontFamilyName, sizeof(japanese.sdFontFamilyName), "BITTER");
  SETTINGS.saves = 0;

  EXPECT_EQ(FontInstaller::deleteFamily("Bitter"), FontInstaller::Error::OK);
  EXPECT_FALSE(Storage.exists(FONT));
  EXPECT_STREQ(SETTINGS.sdFontFamilyName, "");
  EXPECT_STREQ(SETTINGS.uiFontFamilyName, "");
  EXPECT_STREQ(japanese.sdFontFamilyName, "");
  EXPECT_EQ(SETTINGS.saves, 1);
}

TEST_F(FontInstallerTest, DeletingAFamilyKeepsOtherFontSettings) {
  snprintf(SETTINGS.sdFontFamilyName, sizeof(SETTINGS.sdFontFamilyName), "Lora");
  snprintf(SETTINGS.uiFontFamilyName, sizeof(SETTINGS.uiFontFamilyName), "Bitter Pro");
  auto& japanese = SETTINGS.scriptTextProfiles[0];
  snprintf(japanese.sdFontFamilyName, sizeof(japanese.sdFontFamilyName), "Lora");
  SETTINGS.saves = 0;

  EXPECT_EQ(FontInstaller::deleteFamily("Bitter"), FontInstaller::Error::OK);
  EXPECT_STREQ(SETTINGS.sdFontFamilyName, "Lora");
  EXPECT_STREQ(SETTINGS.uiFontFamilyName, "Bitter Pro");
  EXPECT_STREQ(japanese.sdFontFamilyName, "Lora");
  EXPECT_EQ(SETTINGS.saves, 0);
}

TEST_F(FontInstallerTest, AFamilyThatIsAlreadyGoneIsForgottenInTheSettings) {
  snprintf(SETTINGS.uiFontFamilyName, sizeof(SETTINGS.uiFontFamilyName), "Lora");
  SETTINGS.saves = 0;

  EXPECT_EQ(FontInstaller::deleteFamily("Lora"), FontInstaller::Error::OK);
  EXPECT_STREQ(SETTINGS.uiFontFamilyName, "");
  EXPECT_EQ(SETTINGS.saves, 1);
  EXPECT_TRUE(Storage.exists(FONT));
}

TEST_F(FontInstallerTest, AFolderNameInAnotherCaseIsTheSameFamily) {
  fake::reset();
  fake::add("/.fonts/bitter/Bitter_14.cpfont", oldFont);
  ASSERT_TRUE(registry.discover());
  EXPECT_TRUE(installer.isFamilyInstalled("Bitter"));
  EXPECT_TRUE(installer.isFamilyInstalled("bitter"));
  EXPECT_FALSE(installer.isFamilyInstalled("Bitter Pro"));
}
TEST_F(FontInstallerTest, AFamilyIsMissingOnlyWhenTheCardReadsTheFontFolder) {
  using OnCard = FontInstaller::OnCard;
  EXPECT_EQ(FontInstaller::familyOnCard("Bitter"), OnCard::Present);
  EXPECT_EQ(FontInstaller::familyOnCard("Lora"), OnCard::Missing);

  // No font folder: the root decides.
  fake::reset();
  fake::add("/book.epub");
  EXPECT_EQ(FontInstaller::familyOnCard("Lora"), OnCard::Missing);

  // A card that reads nothing.
  fake::reset();
  EXPECT_EQ(FontInstaller::familyOnCard("Bitter"), OnCard::Unknown);
}
}  // namespace
