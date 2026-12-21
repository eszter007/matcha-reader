#include <HalStorage.h>
#include <SdCardFontRegistry.h>
#include <gtest/gtest.h>

#include <iterator>
#include <string>

#include "ReaderFontSizes.h"

namespace {

constexpr const char* BUILTINS[] = {"NotoSans", "NotoSerif"};

void addFace(const std::string& path) {
  const char bytes[12] = {static_cast<char>(400 >> 8), static_cast<char>(400 & 255), 0};
  fake::add(path, std::string(bytes, sizeof(bytes)));
}

class BuiltinFamilyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    registry.setBuiltinFamilies(BUILTINS, std::size(BUILTINS));
  }
  void TearDown() override { fake::reset(); }

  SdCardFontRegistry registry;
};

TEST_F(BuiltinFamilyTest, ListedWithAllFourStylesWhenTheCardHasNone) {
  registry.discover();
  for (const char* name : BUILTINS) {
    const auto* family = registry.findBuiltinFamily(name);
    ASSERT_NE(family, nullptr) << name;
    EXPECT_EQ(registry.findCardFamily(name), nullptr);
    EXPECT_TRUE(family->vector);
    EXPECT_EQ(family->root, nullptr);
    ASSERT_EQ(family->files.size(), 4u);
    for (uint8_t style = 0; style < 4; style++) EXPECT_NE(family->findFile(0, style), nullptr);
    char path[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
    EXPECT_FALSE(family->filePath(family->files[0], path, sizeof(path)));
  }
}

TEST_F(BuiltinFamilyTest, SortedAmongCardFamilies) {
  addFace("/fonts/Literata/Literata-Regular.ttf");
  addFace("/fonts/Ubuntu/Ubuntu-Regular.ttf");
  registry.discover();
  const auto& families = registry.getFamilies();
  ASSERT_EQ(families.size(), 4u);
  EXPECT_EQ(families[0].name, "Literata");
  EXPECT_EQ(families[1].name, "NotoSans");
  EXPECT_EQ(families[2].name, "NotoSerif");
  EXPECT_EQ(families[3].name, "Ubuntu");
}

TEST_F(BuiltinFamilyTest, ACardFamilyOfTheSameNameWins) {
  addFace("/fonts/notosans/NotoSans-Regular.ttf");
  registry.discover();
  EXPECT_EQ(registry.findBuiltinFamily("NotoSans"), nullptr);
  int sansRows = 0;
  for (const auto& family : registry.getFamilies()) {
    if (strcasecmp(family.name.c_str(), "NotoSans") == 0) sansRows++;
  }
  EXPECT_EQ(sansRows, 1);
  EXPECT_NE(registry.findBuiltinFamily("NotoSerif"), nullptr);
}

TEST_F(BuiltinFamilyTest, ACardFamilySpelledWithASpaceWins) {
  addFace("/fonts/Noto Sans/NotoSans-Regular.ttf");
  registry.discover();
  EXPECT_EQ(registry.findBuiltinFamily("NotoSans"), nullptr);
  EXPECT_NE(registry.findCardFamily("Noto Sans"), nullptr);
  EXPECT_TRUE(SdCardFontRegistry::sameFamilyKey("Noto Sans", "notosans"));
  EXPECT_FALSE(SdCardFontRegistry::sameFamilyKey("NotoSans", "NotoSansJP"));
  EXPECT_EQ(registry.getFamilies().size(), 2u);
}

TEST_F(BuiltinFamilyTest, ASavedBuiltinSelectionIsNotUnavailable) {
  SdCardFontRegistry::SavedFamilies saved{"NotoSans", "", false};
  registry.discover(&saved);
  EXPECT_FALSE(saved.readerUnavailable);
}

TEST_F(BuiltinFamilyTest, NoBuiltinsWithoutTheList) {
  SdCardFontRegistry plain;
  plain.discover();
  EXPECT_EQ(plain.findFamily("NotoSerif"), nullptr);
  EXPECT_EQ(plain.findBuiltinFamily("NotoSans"), nullptr);
}

TEST_F(BuiltinFamilyTest, BuiltinRowOffersEveryVectorSize) {
  registry.discover();
  const std::vector<uint8_t> sizes = readerFontPointSizes(&registry, "", nullptr, 0);
  EXPECT_EQ(sizes, std::vector<uint8_t>(std::begin(VECTOR_READER_POINT_SIZES), std::end(VECTOR_READER_POINT_SIZES)));
  EXPECT_EQ(readerFontPointSizes(&registry, "NotoSans", nullptr, 0), sizes);
}

TEST_F(BuiltinFamilyTest, BuiltinRowKeepsFixedSizesWhenTheCardHasANotoSerifFamily) {
  fake::add("/fonts/NotoSerif/NotoSerif_14.cpfont", "x");
  registry.discover();
  const std::vector<uint8_t> sizes = readerFontPointSizes(&registry, "", nullptr, 0);
  EXPECT_EQ(sizes, std::vector<uint8_t>(std::begin(BUILTIN_READER_POINT_SIZES), std::end(BUILTIN_READER_POINT_SIZES)));
}

}  // namespace
