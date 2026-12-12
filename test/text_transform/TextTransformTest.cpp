#include <gtest/gtest.h>

#include <string>

#include "TextTransform.h"

namespace {
std::string transformed(std::string text, const CssTextTransform transform, const bool wordStart = true) {
  text.resize(applyTextTransform(text.data(), transform, wordStart));
  return text;
}
}  // namespace

TEST(TextTransform, UppercaseChangesLatinGreekAndCyrillic) {
  EXPECT_EQ(transformed("café", CssTextTransform::Uppercase), "CAFÉ");
  EXPECT_EQ(transformed("λόγος", CssTextTransform::Uppercase), "ΛΌΓΟΣ");
  EXPECT_EQ(transformed("слово", CssTextTransform::Uppercase), "СЛОВО");
}

TEST(TextTransform, LowercaseChangesLatinGreekAndCyrillic) {
  EXPECT_EQ(transformed("ÉCOLE", CssTextTransform::Lowercase), "école");
  EXPECT_EQ(transformed("ΛΌΓΟΣ", CssTextTransform::Lowercase), "λόγοσ");
  EXPECT_EQ(transformed("СЛОВО", CssTextTransform::Lowercase), "слово");
}

TEST(TextTransform, LowercaseShrinksCapitalSharpS) {
  EXPECT_EQ(transformed("STRA\xE1\xBA\x9E"
                        "E",
                        CssTextTransform::Lowercase),
            "straße");
}

TEST(TextTransform, CapitalizeSkipsLeadingPunctuation) {
  EXPECT_EQ(transformed("\"élan", CssTextTransform::Capitalize), "\"Élan");
  EXPECT_EQ(transformed("ёлка", CssTextTransform::Capitalize), "Ёлка");
  EXPECT_EQ(transformed("élan", CssTextTransform::Capitalize, false), "élan");
}

TEST(TextTransform, LeavesOtherScriptsAlone) {
  EXPECT_EQ(transformed("日本語", CssTextTransform::Uppercase), "日本語");
  EXPECT_EQ(transformed("日本語", CssTextTransform::Capitalize), "日本語");
}
