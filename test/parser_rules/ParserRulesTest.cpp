#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include "lib/Epub/Epub/ParserRules.h"

using namespace parser_rules;

namespace {

bool isListedBlockTag(const char* name) {
  return std::any_of(std::begin(BLOCK_TAGS), std::end(BLOCK_TAGS),
                     [name](const char* tag) { return strcmp(name, tag) == 0; });
}

}  // namespace

TEST(ParserRules, BothReadersStartAParagraphAtTheSharedTags) {
  for (const char* tag : {"p", "li", "div", "blockquote", "aside", "section", "article", "figure", "figcaption"}) {
    EXPECT_TRUE(isListedBlockTag(tag)) << tag;
    EXPECT_TRUE(isVerticalBlockTag(tag)) << tag;
  }
  for (const char* tag : HEADER_TAGS) EXPECT_TRUE(isVerticalBlockTag(tag)) << tag;
}

TEST(ParserRules, OnlyTheHorizontalReaderStartsAParagraphAtTheseTags) {
  for (const char* tag : {"br", "ol", "ul", "pre", "BR", "Ol", "UL", "PRE"}) {
    EXPECT_FALSE(isVerticalBlockTag(tag)) << tag;
  }
  for (const char* tag : {"br", "ol", "ul", "pre"}) EXPECT_TRUE(isListedBlockTag(tag)) << tag;
  // An exception that is not a block tag would be a typing mistake.
  for (const char* tag : HORIZONTAL_ONLY_BLOCK_TAGS) EXPECT_TRUE(isListedBlockTag(tag)) << tag;
}

TEST(ParserRules, VerticalReaderIgnoresCase) {
  for (const char* tag : {"P", "Div", "H1", "h6", "BLOCKQUOTE", "FigCaption"}) {
    EXPECT_TRUE(isVerticalBlockTag(tag)) << tag;
  }
}

TEST(ParserRules, InlineAndSimilarTagsStartNoParagraph) {
  for (const char* tag : {"", "span", "a", "b", "img", "table", "td", "hr", "h", "h7", "pp", "header", "br/"}) {
    EXPECT_FALSE(isListedBlockTag(tag)) << tag;
    EXPECT_FALSE(isVerticalBlockTag(tag)) << tag;
  }
}
