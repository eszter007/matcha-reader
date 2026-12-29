#include <DefinitionParts.h>
#include <DictIndex.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "LookupSections.h"

namespace {

const std::string SEP = DEFINITION_ENTRY_SEPARATOR;

// The lookup's own word: `headword` with the header fields it already took out of the text.
std::vector<LookupSection> split(std::string definition, const std::string& headword,
                                 const uint8_t dict = DictIndex::DICT_JMDICT, const std::string& retained = "") {
  const std::string reading = "よみ";
  const std::string furigana = "漢[よみ]";
  const std::string grammar = "noun";
  std::vector<LookupSection> sections;
  lookupsections::append(definition, {headword, dict, &reading, &furigana, &grammar, retained}, sections);
  EXPECT_TRUE(definition.empty());
  return sections;
}

// A further word of a touch selection, after the pages already there.
void appendWord(std::vector<LookupSection>& sections, const std::string& headword, const std::string& entry,
                const uint8_t dict) {
  const std::string opened = "開いた";
  const std::string none;
  std::string definition = DEFINITION_ALTERNATIVE_ARROW + headword + "\n" + entry;
  lookupsections::append(definition, {opened, dict, nullptr, nullptr, nullptr, none}, sections);
}

TEST(LookupSections, OnePagePerEntryWithItsSourceAsLabel) {
  const auto pages = split("• book\nJMdict | Tatoeba" + SEP + "【もと】[suffix]\n• origin\n\nJMdict", "本");
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[0].text, "book");
  EXPECT_EQ(pages[0].label, "JMdict | Tatoeba");
  EXPECT_EQ(pages[0].reading, "よみ");
  EXPECT_EQ(pages[0].furigana, "漢[よみ]");
  EXPECT_EQ(pages[0].grammar, "noun");
  EXPECT_EQ(pages[0].kind, StrId::STR_DICT_KIND_VOCAB);
  EXPECT_EQ(pages[1].text, "origin");
  EXPECT_EQ(pages[1].label, "JMdict");
  EXPECT_EQ(pages[1].reading, "もと");
  EXPECT_NE(pages[1].grammar, "noun");
  EXPECT_EQ(pages[1].head, "");
}

TEST(LookupSections, TheSameEntryIsShownOnce) {
  EXPECT_EQ(split("【ほん】\n[n]\n• book" + SEP + "【ほん】\n[n]\n• book", "本").size(), 1u);
  // Another reading is another entry.
  EXPECT_EQ(split("【ほん】\n[n]\n• book" + SEP + "【もと】\n[n]\n• book", "本").size(), 2u);
}

TEST(LookupSections, ANameEntryThatHoldsAnotherReplacesIt) {
  const auto pages = split("Hino\nJMnedict" + SEP + "Hino\nHigo" + SEP + "Higo", "日後", DictIndex::DICT_NAMES);
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[0].text, "1. Hino\n2. Higo");
  EXPECT_EQ(pages[0].label, "JMnedict");  // kept from the entry it replaced
  EXPECT_EQ(pages[0].reading, "よみ");
  EXPECT_EQ(pages[0].kind, StrId::STR_DICT_KIND_NAME);
  EXPECT_EQ(pages[1].text, "1. Higo");  // numbered alone, so no line of the first page
}

TEST(LookupSections, GrammarPagesAreHeadedByTheirPattern) {
  const auto pages =
      split("• thing\n\n" DEFINITION_GRAMMAR_HEADING "ことになる —\nit is decided" + SEP + "it turns out", "こと");
  ASSERT_EQ(pages.size(), 3u);
  EXPECT_EQ(pages[0].head, "");
  for (const size_t i : {1u, 2u}) {
    EXPECT_EQ(pages[i].kind, StrId::STR_DICT_KIND_GRAMMAR);
    EXPECT_EQ(pages[i].head, "ことになる");
    EXPECT_EQ(pages[i].label, "STR_DICT_KIND_GRAMMAR");
    EXPECT_EQ(pages[i].text.find("Grammar:"), std::string::npos);
  }
}

TEST(LookupSections, KanjiPagesComeUnderTheirCharacter) {
  const auto pages = split("• school\n\n— Kanji: 学 —\n• study" + SEP + "• learning\n\n— Kanji: 校 —\n• exam", "学校");
  ASSERT_EQ(pages.size(), 4u);
  EXPECT_EQ(pages[0].kind, StrId::STR_DICT_KIND_VOCAB);
  EXPECT_EQ(pages[1].head, "学");
  EXPECT_EQ(pages[2].head, "学");
  EXPECT_EQ(pages[3].head, "校");
  EXPECT_EQ(pages[3].text, "exam");
  EXPECT_EQ(pages[3].kind, StrId::STR_DICT_KIND_KANJI);
}

TEST(LookupSections, AnAlternativeHeadwordNamesItsPages) {
  const auto pages = split("• to understand" + SEP + DEFINITION_ALTERNATIVE_ARROW "分かつ\n【わかつ】\n• to divide" +
                               SEP + "• to share\n\n" + DEFINITION_GRAMMAR_HEADING "て —\nand",
                           "分かる");
  ASSERT_EQ(pages.size(), 4u);
  EXPECT_EQ(pages[0].head, "");
  EXPECT_EQ(pages[1].head, "分かつ");
  EXPECT_EQ(pages[1].reading, "わかつ");
  EXPECT_EQ(pages[1].text, "to divide");
  EXPECT_EQ(pages[2].head, "分かつ");
  EXPECT_EQ(pages[3].head, "て");
}

TEST(LookupSections, TheBestMatchesComeFirst) {
  auto pages = split("• to hang" + SEP + "• to concern" + SEP + DEFINITION_ALTERNATIVE_ARROW "ない\n• not\n\n" +
                         DEFINITION_GRAMMAR_HEADING "まで —\nuntil" + SEP +
                         "even\n\n" DEFINITION_GRAMMAR_HEADING "させる —\nto make",
                     "かかる");
  ASSERT_EQ(pages.size(), 6u);
  lookupsections::bestMatchesFirst(pages, {{"させる", "", true}, {"ない", "", false}, {"たい", "", true}}, "まで");
  std::string order;
  for (const auto& page : pages) order += (page.head.empty() ? page.text : page.head) + ' ';
  EXPECT_EQ(pages[3].text, "until");
  EXPECT_EQ(order, "to hang させる ない まで to concern まで ");
}

// The same senses under another headword (足りる, 足る) are a page of their own.
TEST(LookupSections, TheSameSensesUnderAnotherHeadwordStay) {
  const auto pages = split(
      "【たりる】\n• to be enough" + SEP + DEFINITION_ALTERNATIVE_ARROW "足る\n【たりる】\n• to be enough", "足りる");
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[1].head, "足る");
}

TEST(LookupSections, EntriesUnderABooksNameKeepTheirOwnHeadword) {
  const auto pages =
      split("In this book: とうきょうたろう" + SEP + "• Tokyo", "東京太郎", DictIndex::DICT_JMDICT, "東京");
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[0].head, "");
  EXPECT_EQ(pages[1].head, "東京");
}

TEST(LookupSections, AFurtherWordKeepsToItsOwnPages) {
  auto pages = split("【ねこ】\n• cat", "猫");
  appendWord(pages, "犬", "• dog", DictIndex::DICT_JMDICT);
  appendWord(pages, "猫", "【ねこ】\n• cat", DictIndex::DICT_JMDICT);  // as on the first page, and kept
  appendWord(pages, "日後", "Hino", DictIndex::DICT_NAMES);
  ASSERT_EQ(pages.size(), 4u);
  EXPECT_EQ(pages[1].head, "犬");
  EXPECT_EQ(pages[1].reading, "");  // not the opened word's
  EXPECT_EQ(pages[2].head, "猫");
  EXPECT_EQ(pages[3].kind, StrId::STR_DICT_KIND_NAME);
}

TEST(LookupSections, NothingToCutAddsNoPage) {
  std::vector<LookupSection> sections;
  std::string definition;
  const std::string empty;
  lookupsections::append(definition, {empty, 0, nullptr, nullptr, nullptr, empty}, sections);
  EXPECT_TRUE(sections.empty());
}

TEST(LookupSections, MovesAnEntryToTheFront) {
  const auto moved = [](const int index) {
    std::string definition = "first" + SEP + "2" + SEP + "third one";
    auto entry = lookupsections::firstEntry(definition);
    for (int i = 0; i < index; i++) EXPECT_TRUE(lookupsections::nextEntry(definition, entry));
    lookupsections::moveToFront(definition, entry);
    return definition;
  };
  EXPECT_EQ(moved(0), "first" + SEP + "2" + SEP + "third one");
  EXPECT_EQ(moved(1), "2" + SEP + "first" + SEP + "third one");
  EXPECT_EQ(moved(2), "third one" + SEP + "first" + SEP + "2");
  std::string single = "only";
  auto entry = lookupsections::firstEntry(single);
  EXPECT_EQ(entry.end, 4u);
  EXPECT_FALSE(lookupsections::nextEntry(single, entry));
}

TEST(LookupSections, OnlyGrammarEntriesKeepTheirOrder) {
  const std::string none;
  const std::string word = "まで";
  std::string definition = "until" + SEP + "even";
  std::vector<LookupSection> pages;
  lookupsections::append(definition, {word, DictIndex::DICT_GRAMMAR, nullptr, nullptr, nullptr, none}, pages);
  ASSERT_EQ(pages.size(), 2u);
  lookupsections::bestMatchesFirst(pages, {}, "");
  EXPECT_EQ(pages[0].kind, StrId::STR_DICT_KIND_GRAMMAR);
  EXPECT_EQ(pages[1].head, "まで");
  EXPECT_EQ(pages[0].text, "until");
  EXPECT_EQ(pages[1].text, "even");
  // A further word of a touch selection names its pages with the arrow line.
  appendWord(pages, "ことは", "indeed" + SEP + "certainly", DictIndex::DICT_GRAMMAR);
  ASSERT_EQ(pages.size(), 4u);
  EXPECT_EQ(pages[2].text, "indeed");
  EXPECT_EQ(pages[2].head, "ことは");
  EXPECT_EQ(pages[3].head, "ことは");
}

}  // namespace
