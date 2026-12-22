#include <HalStorage.h>
#include <SdCardFontRegistry.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <new>
#include <string>

namespace {
size_t failNextArraySize = 0;
}  // namespace

// Fail one nothrow array allocation of exactly failNextArraySize bytes; the
// registry copies a non-canonical filename through makeUniqueNoThrow<char[]>.
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  if (failNextArraySize != 0 && size == failNextArraySize) {
    failNextArraySize = 0;
    return nullptr;
  }
  return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](size_t size) {
  void* allocation = std::malloc(size == 0 ? 1 : size);
  if (!allocation) std::abort();
  return allocation;
}
void operator delete[](void* allocation) noexcept { std::free(allocation); }
void operator delete[](void* allocation, size_t) noexcept { std::free(allocation); }
void operator delete[](void* allocation, const std::nothrow_t&) noexcept { std::free(allocation); }

namespace {

std::string pathOf(const SdCardFontFamilyInfo& family, const SdCardFontFileInfo& file) {
  char out[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  EXPECT_TRUE(family.filePath(file, out, sizeof(out)));
  return out;
}

class SdFontRegistryTest : public ::testing::Test {
 protected:
  void SetUp() override { fake::reset(); }
  void TearDown() override { fake::reset(); }
  SdCardFontRegistry registry;
};

TEST_F(SdFontRegistryTest, CanonicalNamesStoreNoFileString) {
  fake::add("/.fonts/Bitter/Bitter_12.cpfont");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont");

  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bitter");
  ASSERT_NE(family, nullptr);
  EXPECT_STREQ(family->root, SdCardFontRegistry::FONTS_DIR_HIDDEN);
  ASSERT_EQ(family->files.size(), 2u);
  for (const auto& file : family->files) EXPECT_EQ(file.name, nullptr);

  const auto* file14 = family->findFile(14);
  ASSERT_NE(file14, nullptr);
  EXPECT_EQ(pathOf(*family, *file14), "/.fonts/Bitter/Bitter_14.cpfont");
  EXPECT_EQ(pathOf(*family, *family->findFile(12)), "/.fonts/Bitter/Bitter_12.cpfont");
}

TEST_F(SdFontRegistryTest, OtherStemsAndZeroPaddedSizesKeepTheirFilename) {
  fake::add("/fonts/Bookerly/Bookerly-SD_14.cpfont");
  fake::add("/fonts/Bookerly/Bookerly_016.cpfont");

  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bookerly");
  ASSERT_NE(family, nullptr);
  EXPECT_STREQ(family->root, SdCardFontRegistry::FONTS_DIR_VISIBLE);

  const auto* file14 = family->findFile(14);
  ASSERT_NE(file14, nullptr);
  EXPECT_STREQ(file14->name.get(), "Bookerly-SD_14.cpfont");
  EXPECT_EQ(pathOf(*family, *file14), "/fonts/Bookerly/Bookerly-SD_14.cpfont");

  const auto* file16 = family->findFile(16);
  ASSERT_NE(file16, nullptr);
  EXPECT_STREQ(file16->name.get(), "Bookerly_016.cpfont");
  EXPECT_EQ(pathOf(*family, *file16), "/fonts/Bookerly/Bookerly_016.cpfont");
}

TEST_F(SdFontRegistryTest, HiddenRootWinsAndKeepsItsOwnRoot) {
  fake::add("/.fonts/Lora/Lora_14.cpfont");
  fake::add("/fonts/Lora/Lora_18.cpfont");
  fake::add("/fonts/Inter/Inter_14.cpfont");

  ASSERT_TRUE(registry.discover());
  ASSERT_EQ(registry.getFamilyCount(), 2);
  const auto* lora = registry.findFamily("Lora");
  ASSERT_NE(lora, nullptr);
  EXPECT_STREQ(lora->root, SdCardFontRegistry::FONTS_DIR_HIDDEN);
  EXPECT_FALSE(lora->hasSize(18));
  const auto* inter = registry.findFamily("Inter");
  ASSERT_NE(inter, nullptr);
  EXPECT_EQ(pathOf(*inter, inter->files[0]), "/fonts/Inter/Inter_14.cpfont");
}

// A listing that ends early (low heap) is reported, so a family it missed is not taken as deleted.
TEST_F(SdFontRegistryTest, AListingCutShortIsReportedUntilAFullScan) {
  fake::add("/.fonts/Lora/Lora_14.cpfont");
  fake::add("/.fonts/Lora/Lora_18.cpfont");
  fake::add("/.fonts/Inter/Inter_14.cpfont");

  fake::cutListingPath = "/.fonts";
  registry.discover();
  EXPECT_TRUE(registry.scanCutShort());
  EXPECT_EQ(registry.getFamilyCount(), 1);

  fake::cutListingPath = "/.fonts/Lora";
  registry.discover();
  EXPECT_TRUE(registry.scanCutShort());

  fake::cutListingPath.clear();
  ASSERT_TRUE(registry.discover());
  EXPECT_FALSE(registry.scanCutShort());
  EXPECT_EQ(registry.getFamilyCount(), 2);
}

TEST_F(SdFontRegistryTest, OutOfMemoryNameCopySkipsOnlyThatFile) {
  fake::add("/.fonts/Bookerly/Bookerly-SD_14.cpfont");
  fake::add("/.fonts/Bookerly/Bookerly_16.cpfont");

  failNextArraySize = sizeof("Bookerly-SD_14.cpfont");
  ASSERT_TRUE(registry.discover());
  EXPECT_EQ(failNextArraySize, 0u);
  const auto* family = registry.findFamily("Bookerly");
  ASSERT_NE(family, nullptr);
  EXPECT_EQ(family->findFile(14), nullptr);
  ASSERT_NE(family->findFile(16), nullptr);
  EXPECT_EQ(pathOf(*family, *family->findFile(16)), "/.fonts/Bookerly/Bookerly_16.cpfont");
}

TEST_F(SdFontRegistryTest, OverlongPathsAreSkippedAtDiscovery) {
  // "/.fonts/" + 100 + "/" + 100 + "_14.cpfont" = 219 bytes: over PATH_BUFFER_SIZE.
  const std::string longName(100, 'L');
  fake::add("/.fonts/" + longName + "/" + longName + "_14.cpfont");
  fake::add("/.fonts/" + longName + "/Short_16.cpfont");  // 124 bytes: fits
  // The 120-byte filename fits the 128-byte name buffer, but the 239-byte path
  // does not fit PATH_BUFFER_SIZE.
  const std::string onlyLong(110, 'O');
  fake::add("/.fonts/" + onlyLong + "/" + onlyLong + "_12.cpfont");

  ASSERT_TRUE(registry.discover());
  EXPECT_EQ(registry.findFamily(onlyLong), nullptr);  // no loadable file left
  const auto* family = registry.findFamily(longName);
  ASSERT_NE(family, nullptr);
  ASSERT_EQ(family->files.size(), 1u);
  EXPECT_EQ(family->findFile(14), nullptr);
  const auto* nearest = family->findNearestSize(14);
  ASSERT_NE(nearest, nullptr);
  EXPECT_EQ(nearest->pointSize, 16);
  EXPECT_EQ(pathOf(*family, *nearest), "/.fonts/" + longName + "/Short_16.cpfont");
}

TEST_F(SdFontRegistryTest, PowerLossDuringReplaceRestoresTheOldFont) {
  fake::add("/.fonts/Bitter/Bitter_12.cpfont");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont.bak", "old");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont.part", "new");
  // exFAT: the new name exists, but is still empty.
  fake::add("/.fonts/Bitter/Bitter_16.cpfont", "");
  fake::add("/.fonts/Bitter/Bitter_16.cpfont.bak", "old");
  fake::add("/.fonts/Bitter/Bitter_16.cpfont.part", "new");

  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bitter");
  ASSERT_NE(family, nullptr);
  EXPECT_EQ(family->files.size(), 3u);
  for (const char* font : {"/.fonts/Bitter/Bitter_14.cpfont", "/.fonts/Bitter/Bitter_16.cpfont"}) {
    const auto restored = fake::files.find(font);
    ASSERT_NE(restored, fake::files.end()) << font;
    EXPECT_EQ(std::string(restored->second->bytes.begin(), restored->second->bytes.end()), "old") << font;
  }
}

TEST_F(SdFontRegistryTest, OtherBackupsAreLeftAlone) {
  // Replaced, but the power went before the backup was removed: the new font stays.
  fake::add("/.fonts/Bitter/Bitter_14.cpfont", "new");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont.bak", "old");
  // A copy the user made.
  fake::add("/.fonts/Bitter/Bitter_16.cpfont.bak", "mine");

  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bitter");
  ASSERT_NE(family, nullptr);
  EXPECT_EQ(family->files.size(), 1u);
  EXPECT_EQ(fake::files["/.fonts/Bitter/Bitter_14.cpfont"]->bytes[0], 'n');
  EXPECT_EQ(fake::files.count("/.fonts/Bitter/Bitter_16.cpfont.bak"), 1u);
}

TEST_F(SdFontRegistryTest, FailedRestoreDoesNotRepeatTheScan) {
  fake::add("/.fonts/Bitter/Bitter_12.cpfont");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont.bak");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont.part");
  fake::failRename = 0;

  ASSERT_TRUE(registry.discover());
  ASSERT_NE(registry.findFamily("Bitter"), nullptr);
  EXPECT_EQ(registry.findFamily("Bitter")->files.size(), 1u);
  EXPECT_EQ(fake::files.count("/.fonts/Bitter/Bitter_14.cpfont.bak"), 1u);
}

TEST_F(SdFontRegistryTest, PrepareReplaceRestoresAnInterruptedReplace) {
  fake::add("/fonts/Bitter/Bitter_14.cpfont.bak", "old");
  fake::add("/fonts/Bitter/Bitter_14.cpfont.part", "new");
  EXPECT_TRUE(SdCardFontRegistry::prepareReplace("/fonts/Bitter/Bitter_14.cpfont"));
  EXPECT_EQ(fake::files["/fonts/Bitter/Bitter_14.cpfont"]->bytes[0], 'o');
  EXPECT_EQ(fake::files.count("/fonts/Bitter/Bitter_14.cpfont.bak"), 0u);

  // A copy the user made, with no .part file beside it.
  fake::add("/fonts/Bitter/Bitter_16.cpfont.bak", "mine");
  EXPECT_TRUE(SdCardFontRegistry::prepareReplace("/fonts/Bitter/Bitter_16.cpfont"));
  EXPECT_EQ(fake::files.count("/fonts/Bitter/Bitter_16.cpfont"), 0u);

  fake::add("/fonts/Bitter/Bitter_18.cpfont.bak", "old");
  fake::add("/fonts/Bitter/Bitter_18.cpfont.part", "new");
  fake::failRename = 0;
  EXPECT_FALSE(SdCardFontRegistry::prepareReplace("/fonts/Bitter/Bitter_18.cpfont"));
}

TEST_F(SdFontRegistryTest, ScannedFontPathsAreFoundInAnyCase) {
  EXPECT_TRUE(SdCardFontRegistry::isInFontRoot("/fonts/Bitter/Bitter_14.cpfont"));
  EXPECT_TRUE(SdCardFontRegistry::isInFontRoot("/.fonts/Bitter/Bitter_14.cpfont"));
  EXPECT_TRUE(SdCardFontRegistry::isInFontRoot("/Fonts/Loose.ttf"));
  EXPECT_FALSE(SdCardFontRegistry::isInFontRoot("/fonts"));
  EXPECT_FALSE(SdCardFontRegistry::isInFontRoot("/fontsx/Loose.ttf"));
  EXPECT_FALSE(SdCardFontRegistry::isInFontRoot("/books/fonts/Loose.ttf"));
  // Deeper than the font scan reads.
  EXPECT_FALSE(SdCardFontRegistry::isInFontRoot("/fonts/Bitter/old/Bitter_14.cpfont"));
}

TEST_F(SdFontRegistryTest, AChangeOfAFontFolderIsAChangeOfFonts) {
  for (const char* path : {"/fonts", "/.Fonts", "/fonts/Bitter", "/.fonts/Bitter/Bitter_14.cpfont", "/fonts/a.ttf"}) {
    EXPECT_TRUE(SdCardFontRegistry::touchesFonts(path)) << path;
  }
  for (const char* path : {"/", "/books/a.epub", "/fontsx", "/books/fonts"}) {
    EXPECT_FALSE(SdCardFontRegistry::touchesFonts(path)) << path;
  }
}

TEST_F(SdFontRegistryTest, FilePathReportsTruncation) {
  fake::add("/.fonts/Bitter/Bitter_14.cpfont");
  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bitter");
  ASSERT_NE(family, nullptr);

  char tiny[16];
  EXPECT_FALSE(family->filePath(family->files[0], tiny, sizeof(tiny)));
  EXPECT_EQ(tiny[sizeof(tiny) - 1], '\0');
}

}  // namespace
