#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#include "lib/Epub/Epub/HtmlClassScan.h"
#include "test/ScopedTempDir.h"

namespace {

using Names = std::vector<std::string>;

// The names out of `candidates` that a scan of `html` finds.
Names found(const std::string& html, const Names& candidates) {
  ScopedTempDir dir;
  const std::string path = (dir.path() / "c.xhtml").string();
  std::ofstream(path) << html;
  CssClassFilter classes;
  EXPECT_TRUE(collectHtmlClasses(path, classes));
  Names out;
  for (const std::string& name : candidates) {
    if (classes.mayContain(name)) out.push_back(name);
  }
  return out;
}

}  // namespace

TEST(HtmlClassScan, FindsEachClass) {
  EXPECT_EQ(found("<p class=\"a b\">x</p><p CLASS=\"B c\">d</p>", {"a", "b", "c", "d", "a b", "x", "p"}),
            (Names{"a", "b", "c"}));
}

TEST(HtmlClassScan, ReadsSingleQuotedClasses) {
  EXPECT_EQ(found("<p class='a b'>x</p><span class='c'>y</span>", {"a", "b", "c", "y"}), (Names{"a", "b", "c"}));
}

// A quote of the other kind is part of the value, as an XML parser reads it.
TEST(HtmlClassScan, AValueEndsAtItsOwnQuote) {
  EXPECT_EQ(found("<p class='a\"b'>x</p><p class=\"c'd\">y</p>", {"a\"b", "c'd", "a", "c"}), (Names{"a\"b", "c'd"}));
}

TEST(HtmlClassScan, AllowsSpacesRoundTheEqualsSign) {
  EXPECT_EQ(found("<p class = \"a\">x</p><p class\n=\n'b'>y</p>", {"a", "b", "x"}), (Names{"a", "b"}));
}

// Every name counts, however many there are and however long they are.
TEST(HtmlClassScan, FindsAllOfManyAndLongNames) {
  const std::string longName(200, 'n');
  std::string html = "<p class=\"" + longName + "\">x</p>";
  Names names{longName};
  for (int i = 0; i < 500; i++) {
    names.push_back("name" + std::to_string(i));
    html += "<p class=\"" + names.back() + "\">x</p>";
  }
  EXPECT_EQ(found(html, names), names);
}

TEST(HtmlClassScan, AFileThatCannotBeReadHasNoList) {
  CssClassFilter classes;
  EXPECT_FALSE(collectHtmlClasses("/nowhere/c.xhtml", classes));
}
