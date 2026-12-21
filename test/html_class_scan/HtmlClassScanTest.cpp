#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#include "lib/Epub/Epub/HtmlClassScan.h"
#include "test/ScopedTempDir.h"

namespace {

std::vector<std::string> classesOf(const std::string& html) {
  ScopedTempDir dir;
  const std::string path = (dir.path() / "c.xhtml").string();
  std::ofstream(path) << html;
  std::vector<std::string> out;
  collectHtmlClasses(path, out, 64);
  return out;
}

using Names = std::vector<std::string>;

}  // namespace

TEST(HtmlClassScan, CollectsEachClassOnce) {
  EXPECT_EQ(classesOf("<p class=\"a b\">x</p><p CLASS=\"B c\">y</p>"), (Names{"a", "b", "c"}));
}

TEST(HtmlClassScan, ReadsSingleQuotedClasses) {
  EXPECT_EQ(classesOf("<p class='a b'>x</p><span class='c'>y</span>"), (Names{"a", "b", "c"}));
}

// A quote of the other kind is part of the value, as an XML parser reads it.
TEST(HtmlClassScan, AValueEndsAtItsOwnQuote) {
  EXPECT_EQ(classesOf("<p class='a\"b'>x</p><p class=\"c'd\">y</p>"), (Names{"a\"b", "c'd"}));
}
