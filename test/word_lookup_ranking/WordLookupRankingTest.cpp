// Which entry word lookup shows first, and how far a polite volitional matches.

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

class WordLookupRanking : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = tempDir_.path();
    constexpr uint8_t OTHER = DictIndexRecord::POS_OTHER;
    buildDictionary(root_, {{"中", 255, OTHER, "【じゅう】\n\n[suffix] \n• through"},
                            {"中", 255, OTHER, "【なか】\n\n[noun] \n• inside"},
                            {"中", 227, OTHER, "【うち】\n\n[noun] \n• within"},
                            {"日", 255, OTHER, "【にち】\n\n[noun] [abbr.] \n• Sunday"},
                            {"日", 255, OTHER, "【ひ】\n\n[noun] \n• day"},
                            {"清める", 128, DictIndexRecord::POS_V1, "【きよめる】\n\n[1-dan] \n• to purify"}});
    testRoot() = root_.string();
    DictIndex::releaseCaches();
  }
  void TearDown() override { DictIndex::releaseCaches(); }
  ScopedTempDir tempDir_;
  std::filesystem::path root_;
};

TEST_F(WordLookupRanking, AffixGoesBehindAnEqualPriorityNoun) {
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup("中から", 0, r));
  EXPECT_EQ(r.entry.definition.rfind("【なか】", 0), 0u) << r.entry.definition;
}

TEST_F(WordLookupRanking, AbbreviationGoesBehindAnEqualPriorityNoun) {
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup("日から", 0, r));
  EXPECT_EQ(r.entry.definition.rfind("【ひ】", 0), 0u) << r.entry.definition;
}

TEST_F(WordLookupRanking, HigherPriorityStillWinsOverANonAffix) {
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup("中", 0, r));
  EXPECT_LT(r.entry.definition.find("【じゅう】"), r.entry.definition.find("【うち】"));
}

TEST_F(WordLookupRanking, PoliteVolitionalMatchesTheWholeVerb) {
  const std::string text = "清めましょう";
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup(text, 0, r));
  EXPECT_EQ(r.entry.headword, "清める");
  EXPECT_EQ(r.matchLength, text.size());
}

// lookupAll() over a word longer than the old six-character window, and the prefix answer that
// lets it stop early.
class WordLookupAll : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = tempDir_.path();
    constexpr uint8_t OTHER = DictIndexRecord::POS_OTHER;
    buildDictionary(root_, {{"中", 200, OTHER, "zhong"},
                            {"中华", 150, OTHER, "zhonghua"},
                            {"中华人民共和国", 170, OTHER, "PRC"},
                            {"人民", 190, OTHER, "renmin"},
                            {"联合国安全理事会", 160, OTHER, "UN Security Council"},
                            {"成立", 180, OTHER, "chengli"}});
    testRoot() = root_.string();
    DictIndex::releaseCaches();
  }
  void TearDown() override { DictIndex::releaseCaches(); }
  ScopedTempDir tempDir_;
  std::filesystem::path root_;
};

TEST_F(WordLookupAll, FindsASevenCharacterWordPastPrefixMisses) {
  uint8_t priority[WordLookup::MAX_WINDOW_CHARS] = {};
  const uint8_t found = WordLookup::lookupAll("中华人民共和国成立", 0, priority);
  EXPECT_EQ(found, 0b1000011);  // 中, 中华, 中华人民共和国
  EXPECT_EQ(priority[6], 170);
}

TEST_F(WordLookupAll, AMissReportsWhetherALongerWordStartsWithIt) {
  DictEntry e;
  EXPECT_FALSE(DictIndex::lookupExact("中华人民", e, DictIndex::DICT_ALL, false));
  EXPECT_TRUE(DictIndex::longerHeadwordMayExist());
  EXPECT_FALSE(DictIndex::lookupExact("中国", e, DictIndex::DICT_ALL, false));
  EXPECT_FALSE(DictIndex::longerHeadwordMayExist());
  // Past the last headword in sort order.
  EXPECT_FALSE(DictIndex::lookupExact("龙", e, DictIndex::DICT_ALL, false));
  EXPECT_FALSE(DictIndex::longerHeadwordMayExist());
}

TEST_F(WordLookupAll, StopsAtAPrefixNoHeadwordStartsWith) {
  uint8_t priority[WordLookup::MAX_WINDOW_CHARS] = {};
  EXPECT_EQ(WordLookup::lookupAll("人民共和国", 0, priority), 0b10);
  EXPECT_FALSE(DictIndex::longerHeadwordMayExist());  // stopped at 人民共
}

TEST_F(WordLookupAll, FindsAnEightCharacterWordOnlyWithTheFullWindow) {
  uint8_t priority[WordLookup::MAX_WINDOW_CHARS] = {};
  EXPECT_EQ(WordLookup::lookupAll("联合国安全理事会开会", 0, priority), 0b10000000);
  EXPECT_EQ(priority[7], 160);
  uint8_t shorter[WordLookup::MAX_WINDOW_CHARS] = {};
  EXPECT_EQ(WordLookup::lookupAll("联合国安全理事会开会", 0, shorter, 7), 0);
}

}  // namespace

// A name written only in kanji outside the basic plane still reaches the names dictionary.
class WordLookupNames : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = tempDir_.path();
    constexpr uint8_t OTHER = DictIndexRecord::POS_OTHER;
    buildDictionary(root_, {{"日", 255, OTHER, "【ひ】\n\n[noun] \n• day"}});
    buildDictionary(root_, {{"\xF0\xA0\xAE\xB7", 128, OTHER, "【よし】\n\n[surname] \n• Yoshi"}}, "names");
    testRoot() = root_.string();
    DictIndex::releaseCaches();
  }
  void TearDown() override { DictIndex::releaseCaches(); }
  ScopedTempDir tempDir_;
  std::filesystem::path root_;
};

TEST_F(WordLookupNames, KanjiOutsideTheBasicPlaneReachesTheNamesDictionary) {
  WordLookupResult r;
  ASSERT_TRUE(WordLookup::lookup("\xF0\xA0\xAE\xB7\xE3\x81\x8C", 0, r));  // 𠮷が
  EXPECT_EQ(r.entry.headword, "\xF0\xA0\xAE\xB7");
}
