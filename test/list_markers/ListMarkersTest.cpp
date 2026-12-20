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
