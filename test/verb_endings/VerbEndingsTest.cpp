#include <DictTestFiles.h>
#include <HalStorage.h>
#include <VerbEndings.h>
#include <WordLookup.h>
#include <gtest/gtest.h>

#include <string>

#include "test/ScopedTempDir.h"

namespace {

constexpr uint8_t V1 = DictIndexRecord::POS_V1;
constexpr uint8_t V5 = DictIndexRecord::POS_V5;
constexpr uint8_t VS = DictIndexRecord::POS_VS;
constexpr uint8_t VK = DictIndexRecord::POS_VK;
constexpr uint8_t ADJ = DictIndexRecord::POS_ADJ_I;
constexpr uint8_t OTHER = DictIndexRecord::POS_OTHER;
constexpr uint8_t READING = OTHER | DictIndexRecord::POS_READING;

class VerbEndingsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    testRoot() = dir.path().string();
    buildDictionary(dir.path(),
                    {{"かかる", 255, V5, "to hang"},
                     {"食べる", 255, V1, "to eat"},
                     {"知る", 255, V5, "to know"},
                     {"書く", 255, V5, "to write"},
                     {"読む", 255, V5, "to read"},
                     {"行く", 255, V5, "to go"},
                     {"思わず", 255, OTHER, "[adverb] \n• unintentionally"},
                     {"必ず", 255, OTHER, "[adverb] \n• always"},
                     {"笑い", 255, OTHER, "laugh"},
                     {"話す", 255, V5, "to speak"},
                     {"説明", 255, VS, "explanation"},
                     {"する", 255, VS, "to do"},
                     {"来る", 255, VK, "to come"},
                     {"高い", 255, ADJ, "high"},
                     {"かない", 255, READING, "[noun] \n• wife"},
                     {"ず", 255, READING, "[noun] [suffix] \n• drawing"},
                     {"ず", 127, OTHER, "[suffix] [colloquial] \n• s (pluralizing suffix)"},
                     {"ず", 128, OTHER, "[aux-verb] \n• (does) not"},
                     {"ずに", 128, OTHER, "[exp] \n• without doing\n → Note: after the -nai stem of a verb"},
                     {"たい", 255, READING, "[noun] \n• sea bream"},
                     {"たい", 255, ADJ, "[aux-adj] [adjective] \n• want to do"},
                     {"ない", 255, OTHER, "[aux-adj] [suffix] \n• not"},
                     {"ます", 128, OTHER, "[aux-verb] [polite] \n• polite"},
                     {"そう", 255, OTHER, "[adverb] [kana] \n• in that way"},
                     {"そう", 255, OTHER, "[auxiliary] [na-adj] \n• appearing that"},
                     {"せる", 128, V1, "[aux-verb] [1-dan] \n• causative"},
                     {"れる", 128, V1, "[aux-verb] [1-dan] \n• passive"},
                     {"させる", 127, V1, "[aux-verb] [1-dan] \n• causative"},
                     {"られる", 127, V1, "[aux-verb] [1-dan] \n• passive"},
                     {"て", 128, OTHER, "[particle] \n• and"},
                     {"た", 128, OTHER, "[aux-verb] \n• did"}});
    buildDictionary(dir.path(),
                    {{"ずして", 0, 0, "without"},
                     {"ないで", 0, 0, "without doing"},
                     {"かな", 0, 0, "I wonder"},
                     {"ながら", 0, 0, "while"},
                     {"まい", 0, 0, "will not"},
                     {"ば", 0, 0, "if"},
                     {"たり", 0, 0, "and so on"},
                     {"たら", 0, 0, "if"},
                     {"ても", 0, 0, "even if"},
                     {"なければならない", 0, 0, "must"}},
                    "grammar");
    DictIndex::releaseCaches();
  }
  void TearDown() override { DictIndex::releaseCaches(); }

  // "headword: ending ending", an ending from the grammar dictionary marked with *.
  static std::string forms(const std::string& text, const size_t match, const char* word, const uint8_t flags) {
    std::string out;
    for (const auto& ending : verbendings::find(text, match * 3, word, flags)) out += ending.headword + ' ';
    return out;
  }
  static std::string lookUp(const std::string& text) {
    WordLookupResult word;
    if (!WordLookup::lookup(text, 0, word)) return "";
    std::string out = word.entry.headword + ":";
    for (const auto& ending : verbendings::find(text, word.matchLength, word.entry.headword, word.entry.posFlags)) {
      out += " " + ending.headword + (ending.grammar ? "*" : "");
    }
    return out;
  }

  ScopedTempDir dir;
};

TEST_F(VerbEndingsTest, TheEndingFollowsTheVerb) {
  EXPECT_EQ(lookUp("かからず"), "かかる: ず");
  EXPECT_EQ(lookUp("食べず"), "食べる: ず");
  EXPECT_EQ(lookUp("食べたい"), "食べる: たい");
  EXPECT_EQ(lookUp("書きたかった"), "書く: たい");
  EXPECT_EQ(lookUp("説明せず"), "説明: ず");
  EXPECT_EQ(lookUp("来ない"), "来る: ない");
  EXPECT_EQ(lookUp("高くない"), "高い: ない");
}

TEST_F(VerbEndingsTest, OnlyTheAuxiliaryEntryIsKept) {
  const auto endings = verbendings::find("かからず", 12, "かかる", V5);
  ASSERT_EQ(endings.size(), 1u);
  EXPECT_EQ(endings[0].definition, "[aux-verb] \n• (does) not");
  EXPECT_EQ(lookUp("食べそう"), "食べる: そう");
  EXPECT_NE(verbendings::find("食べそう", 12, "食べる", V1)[0].definition.find("appearing"), std::string::npos);
}

TEST_F(VerbEndingsTest, AnEndingRunsOnPastTheMatch) {
  EXPECT_EQ(lookUp("食べずに寝た"), "食べる: ずに");
  EXPECT_EQ(lookUp("知らずして"), "知る: ずして*");
  EXPECT_EQ(lookUp("食べないで"), "食べる: ないで*");
  EXPECT_EQ(lookUp("書かなければならない"), "書く: なければならない*");
  // りんご is the next word.
  EXPECT_EQ(lookUp("食べたりんご"), "食べる:");
}

TEST_F(VerbEndingsTest, StackedEndingsEachCount) {
  EXPECT_EQ(lookUp("食べさせられる"), "食べる: させる られる");
  EXPECT_EQ(lookUp("書かせる"), "書く: せる");
  EXPECT_EQ(lookUp("話させる"), "話す: せる");
  EXPECT_EQ(lookUp("書かれない"), "書く: れる ない");
}

// The match is the stem alone, or a word of its own, and the ending comes after it.
TEST_F(VerbEndingsTest, AnEndingAfterTheMatch) {
  EXPECT_EQ(lookUp("食べながら"), "食べる: ながら*");
  EXPECT_EQ(lookUp("読めば"), "読む: ば*");
  EXPECT_EQ(lookUp("行くまい"), "行く: まい*");
  EXPECT_EQ(lookUp("笑いながら"), "笑い: ながら*");
  EXPECT_EQ(lookUp("思わず"), "思わず: ず");
  EXPECT_EQ(lookUp("思わずして"), "思わず: ずして*");
  EXPECT_EQ(lookUp("必ず"), "必ず:");
  EXPECT_EQ(lookUp("書き、たい"), "書く:");
  EXPECT_EQ(lookUp("行くたり"), "行く:");
}

TEST_F(VerbEndingsTest, HelperVerbsAreTakenWhole) {
  EXPECT_EQ(lookUp("食べてくれた"), "食べる:");
  EXPECT_EQ(lookUp("食べてもらう"), "食べる:");
  EXPECT_EQ(lookUp("食べてしまいました"), "食べる: ます");
}

TEST_F(VerbEndingsTest, APastFormGoesOnOnlyWhereItClearlyDoes) {
  EXPECT_EQ(forms("話したいと", 3, "話す", V5), "たい ");
  EXPECT_EQ(forms("話したいくつか", 3, "話す", V5), "");
  EXPECT_EQ(forms("食べたら", 3, "食べる", V1), "たら ");
  EXPECT_EQ(forms("食べたらしい", 3, "食べる", V1), "");
  EXPECT_EQ(forms("食べたりした", 3, "食べる", V1), "たり ");
  EXPECT_EQ(forms("食べたり飲んだり", 3, "食べる", V1), "たり ");
  EXPECT_EQ(forms("食べたりんご", 3, "食べる", V1), "");
  EXPECT_EQ(forms("話したいって", 3, "話す", V5), "たい ");
  EXPECT_EQ(forms("食べてもいい", 3, "食べる", V1), "ても ");
  EXPECT_EQ(forms("食べてもう", 3, "食べる", V1), "");
}

TEST_F(VerbEndingsTest, NounsThatAreStems) {
  EXPECT_EQ(forms("考えながら", 2, "考え", OTHER), "ながら ");
  EXPECT_EQ(forms("見ながら", 1, "見", OTHER), "ながら ");
  EXPECT_EQ(forms("勉強しながら", 2, "勉強", OTHER), "ながら ");
  EXPECT_EQ(forms("書きたくない", 2, "書き", OTHER), "たい ない ");
  EXPECT_EQ(forms("書きたくなる", 2, "書き", OTHER), "たい ");
  EXPECT_EQ(forms("するまい", 2, "する", OTHER), "まい ");
  EXPECT_EQ(forms("本ながら", 1, "本", OTHER), "");
  EXPECT_EQ(forms("おかず", 3, "おかず", OTHER), "");
}

// The kana before the ending belongs to the verb: no かな in 書かない, no "wife" either.
TEST_F(VerbEndingsTest, TheVerbsOwnKanaIsNoEnding) {
  EXPECT_EQ(lookUp("書かない"), "書く: ない");
  EXPECT_EQ(lookUp("書いて"), "書く:");
  EXPECT_EQ(lookUp("食べた"), "食べる:");
  EXPECT_EQ(lookUp("食べる"), "食べる:");
}

TEST_F(VerbEndingsTest, AWordWithoutASharedStartHasNone) {
  EXPECT_TRUE(verbendings::find("お話しします", 18, "話す", V5).empty());
  EXPECT_EQ(verbendings::find("せず", 6, "する", VS).size(), 1u);
}

}  // namespace
