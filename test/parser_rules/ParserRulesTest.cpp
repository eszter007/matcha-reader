#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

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

TEST(ParserRules, OnlyTheHorizontalReaderStartsAParagraphAtABreak) {
  for (const char* tag : {"br", "BR"}) {
    EXPECT_FALSE(isVerticalBlockTag(tag)) << tag;
  }
  EXPECT_TRUE(isListedBlockTag("br"));
  // An exception that is not a block tag would be a typing mistake.
  for (const char* tag : HORIZONTAL_ONLY_BLOCK_TAGS) EXPECT_TRUE(isListedBlockTag(tag)) << tag;
}

TEST(ParserRules, VerticalReaderIgnoresCase) {
  for (const char* tag : {"P", "Div", "H1", "h6", "BLOCKQUOTE", "FigCaption", "Ol", "UL", "PRE"}) {
    EXPECT_TRUE(isVerticalBlockTag(tag)) << tag;
  }
}

TEST(ParserRules, InlineAndSimilarTagsStartNoParagraph) {
  for (const char* tag : {"", "span", "a", "b", "img", "table", "td", "hr", "h", "h7", "pp", "header", "br/"}) {
    EXPECT_FALSE(isListedBlockTag(tag)) << tag;
    EXPECT_FALSE(isVerticalBlockTag(tag)) << tag;
  }
}

TEST(ParserRules, AttributeNamesIgnoreCase) {
  const char* atts[] = {"ID", "a", "Href", "b.xhtml", nullptr};
  EXPECT_STREQ(attribute(atts, "href"), "b.xhtml");
  EXPECT_STREQ(attribute(atts, "id"), "a");
  EXPECT_EQ(attribute(atts, "src"), nullptr);
  EXPECT_EQ(attribute(nullptr, "src"), nullptr);
}

TEST(ParserRules, AnImageShowsItsSourceBeforeAnyLink) {
  const char* src[] = {"xlink:href", "b.png", "SRC", "a.png", nullptr};
  EXPECT_STREQ(imageSource(src), "a.png");
  const char* svg[] = {"width", "10", "xlink:href", "b.png", "href", "c.png", nullptr};
  EXPECT_STREQ(imageSource(svg), "b.png");
  const char* emptySrc[] = {"src", "", "href", "c.png", nullptr};
  EXPECT_STREQ(imageSource(emptySrc), "c.png");
  const char* none[] = {"alt", "x", nullptr};
  EXPECT_EQ(imageSource(none), nullptr);
}

TEST(ParserRules, ClassNamesSplitAtAnyWhiteSpace) {
  const char* atts[] = {"CLASS", "first\tBold\nmr-gen", nullptr};
  EXPECT_TRUE(hasClass(atts, "first"));
  EXPECT_TRUE(hasClass(atts, "bold"));
  EXPECT_TRUE(hasClass(atts, "mr-gen"));
  EXPECT_FALSE(hasClass(atts, "mr"));
  EXPECT_FALSE(hasClass(atts, "first\tbold"));
  std::vector<std::string> names;
  forEachClass(atts, [&](const std::string_view name) { names.emplace_back(name); });
  EXPECT_EQ(names, (std::vector<std::string>{"first", "Bold", "mr-gen"}));
  EXPECT_FALSE(hasClass(nullptr, "first"));
}

TEST(ParserRules, AnEntityIsItsValueOrItself) {
  const auto text = [](const char* s) { return std::string(entityText(s, strlen(s))); };
  EXPECT_EQ(text("&nbsp;"), "\xc2\xa0");
  EXPECT_EQ(text("&hellip;"), "\xe2\x80\xa6");
  EXPECT_EQ(text("&nosuchname;"), "&nosuchname;");
  EXPECT_EQ(text("<!-- note -->"), "");
  EXPECT_EQ(text("&;"), "");
}

TEST(ParserRules, TextCountsCodepointsAndLeavesWhiteSpaceOutOfTheReadableCount) {
  const auto count = [](const char* s) { return countText(s, strlen(s)); };
  EXPECT_EQ(count("ab c").codepoints, 4U);
  EXPECT_EQ(count("ab c").readable, 3U);
  // 漢 \xa0 \u3000 \n 𠀋: 5 codepoints, 2 of them readable.
  const TextCount mixed = count("\xe6\xbc\xa2\xc2\xa0\xe3\x80\x80\n\xf0\xa0\x80\x8b");
  EXPECT_EQ(mixed.codepoints, 5U);
  EXPECT_EQ(mixed.readable, 2U);
  EXPECT_EQ(count("").codepoints, 0U);
}

TEST(ParserRules, SpanIdsAndIdsPastTheCapAreNotKept) {
  const std::vector<std::string> toc = {"chapter-1", "chapter-2"};
  EXPECT_TRUE(keepsAnchor("p", "x", 0, toc));
  EXPECT_TRUE(keepsAnchor("aside", "x", MAX_ANCHORS_PER_CHAPTER - 1, toc));
  EXPECT_FALSE(keepsAnchor("p", "x", MAX_ANCHORS_PER_CHAPTER, toc));
  EXPECT_FALSE(keepsAnchor("span", "x", 0, toc));
  EXPECT_FALSE(keepsAnchor("SPAN", "x", 0, toc));
  EXPECT_TRUE(keepsAnchor("span", "chapter-2", MAX_ANCHORS_PER_CHAPTER, toc));
}

TEST(ParserRules, GaijiIsAWordOfItsOwnInTheClass) {
  for (const char* cls : {"gaiji", "Gaiji", "gaiji-line", "gaiji01", "img_gaiji", "inline gaiji", "gaijin gaiji"}) {
    const char* atts[] = {"src", "g.png", "CLASS", cls, nullptr};
    EXPECT_TRUE(isGaiji(atts)) << cls;
  }
  for (const char* cls : {"", "gaij", "gaijin", "nogaiji", "photo"}) {
    const char* atts[] = {"class", cls, nullptr};
    EXPECT_FALSE(isGaiji(atts)) << cls;
  }
  EXPECT_FALSE(isGaiji(nullptr));
}

TEST(ParserRules, HtmlSpace) {
  for (const char c : {' ', '\t', '\n', '\r'}) EXPECT_TRUE(isHtmlSpace(c)) << static_cast<int>(c);
  for (const char c : {'a', '\0', '\x0b', static_cast<char>(0xA0)}) EXPECT_FALSE(isHtmlSpace(c)) << static_cast<int>(c);
}

TEST(ParserRules, HiddenTextAndPrintedPageNumbersAreSkipped) {
  const char* hidden[] = {"HIDDEN", "", nullptr};
  const char* page[] = {"class", "pg", "epub:type", "pagebreak", nullptr};
  const char* role[] = {"Role", "doc-pagebreak", nullptr};
  const char* other[] = {"epub:type", "PageBreak", "role", "note", nullptr};
  EXPECT_TRUE(VisibleTextUtils::skipsSubtree(hidden));
  EXPECT_FALSE(VisibleTextUtils::isPageBreak(hidden));
  for (const char** atts : {page, role}) {
    EXPECT_TRUE(VisibleTextUtils::skipsSubtree(atts));
    EXPECT_TRUE(VisibleTextUtils::isPageBreak(atts));
  }
  EXPECT_FALSE(VisibleTextUtils::skipsSubtree(other));
  EXPECT_FALSE(VisibleTextUtils::isPageBreak(nullptr));
}
