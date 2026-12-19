#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "lib/Epub/Epub/EpubLink.h"

namespace {

std::string labelOf(const std::initializer_list<const char*> pieces) {
  char label[FOOTNOTE_NUMBER_LEN] = {};
  int len = 0;
  for (const char* piece : pieces) len = epub_link::appendLabel(label, len, piece, static_cast<int>(strlen(piece)));
  epub_link::trimLabel(label);
  return label;
}

}  // namespace

TEST(EpubLink, OnlyLinksInsideTheBookAreInternal) {
  EXPECT_TRUE(epub_link::isInternal("#n1"));
  EXPECT_TRUE(epub_link::isInternal("notes.xhtml#n1"));
  EXPECT_FALSE(epub_link::isInternal(nullptr));
  EXPECT_FALSE(epub_link::isInternal(""));
  EXPECT_FALSE(epub_link::isInternal("https://example.org"));
  EXPECT_FALSE(epub_link::isInternal("mailto:a@example.org"));
  EXPECT_FALSE(epub_link::isInternal("javascript:void(0)"));
}

TEST(EpubLink, LabelDropsBracketsAndFoldsSpaces) {
  EXPECT_EQ(labelOf({"[ 12 ]"}), "12");
  EXPECT_EQ(labelOf({"Chapter \n", " II"}), "Chapter II");
  EXPECT_EQ(labelOf({"[ ]"}), "");
}

TEST(EpubLink, LongLabelEndsOnAWholeCharacter) {
  // 31 bytes hold ten characters of three bytes and one byte of the next.
  EXPECT_EQ(labelOf({"一二三四五六七八九十百千"}), "一二三四五六七八九十");
}
