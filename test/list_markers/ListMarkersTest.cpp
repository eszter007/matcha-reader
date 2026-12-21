#include <Epub/Epub/ListMarkers.h>
#include <gtest/gtest.h>

#include <string>

namespace {
constexpr auto NO_TYPE = std::nullopt;

std::string next(ListMarkers& lists, const std::optional<CssListStyleType> ownType = NO_TYPE) {
  char text[ListMarker::TEXT_SIZE] = "?";
  lists.nextItem(ownType).format(text);
  return text;
}
}  // namespace

TEST(ListMarkers, OrderedListsCountAndOthersHaveBullets) {
  ListMarkers lists;
  lists.open(1, true, NO_TYPE);
  EXPECT_EQ(next(lists), "1");
  EXPECT_EQ(next(lists), "2");
  lists.open(3, false, NO_TYPE);
  EXPECT_EQ(next(lists), "•");
  lists.close(3);
  EXPECT_EQ(next(lists), "3");
}

TEST(ListMarkers, TheTypeOfTheItemWinsOverTheList) {
  ListMarkers lists;
  lists.open(1, false, CssListStyleType::Circle);
  EXPECT_EQ(next(lists), "○");
  EXPECT_EQ(next(lists, CssListStyleType::Square), "■");
  EXPECT_EQ(next(lists, CssListStyleType::NoMarker), "");
  EXPECT_EQ(next(lists, CssListStyleType::Decimal), "1");
  EXPECT_EQ(next(lists), "○");
}

TEST(ListMarkers, OnlyNumberedItemsAreCounted) {
  ListMarkers lists;
  lists.open(1, true, NO_TYPE);
  EXPECT_EQ(next(lists), "1");
  EXPECT_EQ(next(lists, CssListStyleType::NoMarker), "");
  EXPECT_EQ(next(lists), "2");
}

TEST(ListMarkers, AnItemOutsideAListHasABullet) {
  ListMarkers lists;
  EXPECT_EQ(next(lists), "•");
  EXPECT_EQ(next(lists, CssListStyleType::Decimal), "•");
  EXPECT_EQ(next(lists, CssListStyleType::NoMarker), "");
}

TEST(ListMarkers, StartAndValueSetTheNumbers) {
  ListMarkers lists;
  lists.open(1, true, NO_TYPE, "5");
  EXPECT_EQ(next(lists), "5");
  EXPECT_STREQ(
      [&] {
        static char text[ListMarker::TEXT_SIZE];
        lists.nextItem(NO_TYPE, "10").format(text);
        return text;
      }(),
      "10");
  EXPECT_EQ(next(lists), "11");
  lists.open(2, true, NO_TYPE, "0");
  EXPECT_EQ(next(lists), "0");
  lists.close(2);
  lists.open(2, true, NO_TYPE, "-3");  // not a number this reader shows: counts from 1
  EXPECT_EQ(next(lists), "1");
  EXPECT_EQ(lists.nextItem(NO_TYPE, "x").number, 2);
  EXPECT_EQ(lists.nextItem(NO_TYPE, "65535").number, 65535);
  EXPECT_EQ(lists.nextItem(NO_TYPE).number, 65535);
  EXPECT_EQ(lists.nextItem(NO_TYPE, "99999").number, 65535);
}

TEST(ListMarkers, TheEndOfAListThatWasNotOpenedClosesNothing) {
  ListMarkers lists;
  lists.close(1);
  lists.open(1, true, NO_TYPE);
  EXPECT_EQ(next(lists), "1");
  lists.close(3);  // a hidden list inside the item
  EXPECT_EQ(next(lists), "2");
}

TEST(ListMarkers, ListsNestedTooDeepCountOnInTheInnermostOneKept) {
  ListMarkers lists;
  for (int depth = 1; depth <= ListMarkers::MAX_NESTING; depth++) lists.open(depth, true, NO_TYPE);
  EXPECT_EQ(next(lists), "1");
  lists.open(ListMarkers::MAX_NESTING + 1, false, NO_TYPE);
  EXPECT_EQ(next(lists), "2");
  lists.close(ListMarkers::MAX_NESTING + 1);
  lists.close(ListMarkers::MAX_NESTING);
  EXPECT_EQ(next(lists), "1");
}

TEST(ListMarkers, TheLargestNumberFits) {
  char text[ListMarker::TEXT_SIZE];
  ListMarker{CssListStyleType::Decimal, 65535}.format(text);
  EXPECT_STREQ(text, "65535");
}

namespace {
std::string marker(const CssListStyleType type, const uint16_t number) {
  char text[ListMarker::TEXT_SIZE] = "?";
  ListMarker{type, number}.format(text);
  return text;
}
}  // namespace

TEST(ListMarkers, JapaneseAndChineseNumbers) {
  using T = CssListStyleType;
  EXPECT_EQ(marker(T::CjkDecimal, 0), "〇");
  EXPECT_EQ(marker(T::CjkDecimal, 105), "一〇五");
  EXPECT_EQ(marker(T::CjkDecimal, 65535), "六五五三五");

  EXPECT_EQ(marker(T::JapaneseInformal, 0), "〇");
  EXPECT_EQ(marker(T::JapaneseInformal, 3), "三");
  EXPECT_EQ(marker(T::JapaneseInformal, 10), "十");
  EXPECT_EQ(marker(T::JapaneseInformal, 21), "二十一");
  EXPECT_EQ(marker(T::JapaneseInformal, 105), "百五");
  EXPECT_EQ(marker(T::JapaneseInformal, 1110), "千百十");
  EXPECT_EQ(marker(T::JapaneseInformal, 9999), "九千九百九十九");
  EXPECT_EQ(marker(T::JapaneseInformal, 10000), "一〇〇〇〇");

  EXPECT_EQ(marker(T::JapaneseFormal, 0), "零");
  EXPECT_EQ(marker(T::JapaneseFormal, 10), "壱拾");
  EXPECT_EQ(marker(T::JapaneseFormal, 105), "壱百伍");
  EXPECT_EQ(marker(T::JapaneseFormal, 2030), "弐阡参拾");

  EXPECT_EQ(marker(T::CjkIdeographic, 0), "零");
  EXPECT_EQ(marker(T::CjkIdeographic, 10), "十");
  EXPECT_EQ(marker(T::CjkIdeographic, 12), "十二");
  EXPECT_EQ(marker(T::CjkIdeographic, 110), "一百一十");
  EXPECT_EQ(marker(T::CjkIdeographic, 105), "一百零五");
  EXPECT_EQ(marker(T::CjkIdeographic, 1005), "一千零五");
  EXPECT_EQ(marker(T::CjkIdeographic, 1050), "一千零五十");
  EXPECT_EQ(marker(T::CjkIdeographic, 2000), "二千");
}

TEST(ListMarkers, KanaCountWithoutAZero) {
  using T = CssListStyleType;
  EXPECT_EQ(marker(T::Hiragana, 1), "あ");
  EXPECT_EQ(marker(T::Hiragana, 48), "ん");
  EXPECT_EQ(marker(T::Hiragana, 49), "ああ");
  EXPECT_EQ(marker(T::Katakana, 3), "ウ");
  EXPECT_EQ(marker(T::HiraganaIroha, 3), "は");
  EXPECT_EQ(marker(T::HiraganaIroha, 47), "す");
  EXPECT_EQ(marker(T::HiraganaIroha, 48), "いい");
  EXPECT_EQ(marker(T::KatakanaIroha, 1), "イ");
  EXPECT_EQ(marker(T::Hiragana, 0), "0");
  EXPECT_EQ(ListMarker({T::KatakanaIroha, 65535}).characterCount(), 3);
  EXPECT_EQ(ListMarker({T::JapaneseInformal, 9999}).characterCount(), 7);
}

TEST(ListMarkers, JapaneseListsAreCounted) {
  ListMarkers lists;
  lists.open(1, true, CssListStyleType::Hiragana, "2");
  EXPECT_EQ(next(lists), "い");
  EXPECT_EQ(next(lists, CssListStyleType::CjkDecimal), "三");
  EXPECT_EQ(next(lists, CssListStyleType::Disc), "•");
  EXPECT_EQ(next(lists), "え");
  lists.close(1);
  EXPECT_EQ(next(lists, CssListStyleType::KatakanaIroha), "•");
}

TEST(ListMarkers, LettersAndRomanNumerals) {
  using T = CssListStyleType;
  EXPECT_EQ(marker(T::LowerAlpha, 1), "a");
  EXPECT_EQ(marker(T::LowerAlpha, 26), "z");
  EXPECT_EQ(marker(T::LowerAlpha, 27), "aa");
  EXPECT_EQ(marker(T::LowerAlpha, 65535), "crxo");
  EXPECT_EQ(marker(T::UpperAlpha, 28), "AB");
  EXPECT_EQ(marker(T::LowerGreek, 1), "α");
  EXPECT_EQ(marker(T::LowerGreek, 24), "ω");
  EXPECT_EQ(marker(T::LowerGreek, 25), "αα");
  // A font with only some Greek letters counts in numbers from the first it lacks.
  struct Font {
    bool ownFaceHasCodepoint(int, uint32_t cp) const { return cp != 0x03B3; }  // no γ
  };
  EXPECT_EQ(ListMarker({T::LowerGreek, 2}).forFont(Font{}, 0).type, T::LowerGreek);
  EXPECT_EQ(ListMarker({T::LowerGreek, 3}).forFont(Font{}, 0).type, T::Decimal);
  EXPECT_EQ(ListMarker({T::LowerGreek, 27}).forFont(Font{}, 0).type, T::Decimal);  // αγ
  EXPECT_EQ(ListMarker({T::LowerAlpha, 3}).forFont(Font{}, 0).type, T::LowerAlpha);
  EXPECT_EQ(marker(T::LowerRoman, 4), "iv");
  EXPECT_EQ(marker(T::LowerRoman, 1994), "mcmxciv");
  EXPECT_EQ(marker(T::UpperRoman, 3888), "MMMDCCCLXXXVIII");
  EXPECT_EQ(marker(T::UpperRoman, 3999), "MMMCMXCIX");
  // Past the range of a style, the number is decimal.
  EXPECT_EQ(marker(T::UpperRoman, 4000), "4000");
  EXPECT_EQ(marker(T::UpperRoman, 0), "0");
  EXPECT_EQ(marker(T::LowerAlpha, 0), "0");
  for (const T type : {T::LowerAlpha, T::UpperAlpha, T::LowerRoman, T::UpperRoman, T::LowerGreek}) {
    EXPECT_TRUE(ListMarker({type, 1}).isCounted());
    EXPECT_TRUE(ListMarker({type, 1}).isLetterOrNumber());
    EXPECT_FALSE(ListMarker({type, 1}).isCjk());
  }
}

TEST(ListMarkers, LetterListsAreCounted) {
  ListMarkers lists;
  lists.open(1, true, CssListStyleType::UpperRoman, "3");
  EXPECT_EQ(next(lists), "III");
  EXPECT_EQ(next(lists, CssListStyleType::LowerAlpha), "d");
  EXPECT_EQ(next(lists), "V");
}
