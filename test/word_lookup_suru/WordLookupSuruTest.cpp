// JMdict files a suru verb under its noun (嘲笑, not 嘲笑する). WordLookup must reach the noun from
// a conjugated suru verb, or a shorter window wins with a wrong reading (嘲笑さ -> 嘲笑う).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "DictTestFiles.h"
#include "HalStorage.h"
#include "WordLookup.h"
#include "test/ScopedTempDir.h"

namespace {

class WordLookupSuru : public ::testing::TestWithParam<uint8_t> {
 protected:
  void SetUp() override {
    root_ = tempDir_.path();
    // GetParam(): the suru noun's flags -- POS_VS from current converters, POS_OTHER from older ones.
    buildDictionary(root_, {{"嘲笑", 128, GetParam(), "chousho"},
                            {"嘲笑う", 128, DictIndexRecord::POS_V5, "azawarau"},
                            {"に", 128, DictIndexRecord::POS_OTHER, "particle"},
                            {"対", 128, DictIndexRecord::POS_OTHER, "tsui"},
                            {"対する", 128, DictIndexRecord::POS_VS, "tai suru"}});
    testRoot() = root_.string();
    DictIndex::releaseCaches();
  }
  void TearDown() override { DictIndex::releaseCaches(); }
  ScopedTempDir tempDir_;
  std::filesystem::path root_;
};

TEST_P(WordLookupSuru, ConjugatedSuruVerbResolvesToItsNoun) {
  const std::string text = "嘲笑されている";
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup(text, 0, r));
  EXPECT_EQ(r.entry.headword, "嘲笑");
  EXPECT_EQ(r.matchLength, text.size());
}

TEST_P(WordLookupSuru, GodanVerbStillResolves) {
  const std::string text = "嘲笑った";
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup(text, 0, r));
  EXPECT_EQ(r.entry.headword, "嘲笑う");
  EXPECT_EQ(r.matchLength, text.size());
}

TEST_P(WordLookupSuru, SuruVerbHeadwordWinsOverItsNoun) {
  const std::string text = "対して";
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup(text, 0, r));
  EXPECT_EQ(r.entry.headword, "対する");
  EXPECT_EQ(r.matchLength, text.size());
}

TEST_P(WordLookupSuru, KanaStemIsNotTakenAsASuruNoun) {
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup("にする", 0, r));
  EXPECT_EQ(r.matchLength, std::strlen("に"));
}

INSTANTIATE_TEST_SUITE_P(PosFlags, WordLookupSuru,
                         ::testing::Values(DictIndexRecord::POS_VS, DictIndexRecord::POS_OTHER));

}  // namespace
