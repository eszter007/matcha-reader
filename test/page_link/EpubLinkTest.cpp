#include <gtest/gtest.h>

#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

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

namespace {
bool isNote(const std::initializer_list<const char*> attributes, const char* text, const bool superscript = false,
            const bool startsParagraph = false, const char* href = "notes.xhtml#n1") {
  std::vector<const char*> atts(attributes);
  atts.push_back(nullptr);
  epub_link::NoteLink link;
  link.open(atts.data(), startsParagraph);
  link.addText(text, static_cast<int>(strlen(text)), superscript);
  return link.isNote(href, labelOf({text}));
}
}  // namespace

TEST(NoteLink, TheMarkingOfTheBookDecides) {
  EXPECT_TRUE(isNote({"epub:type", "noteref"}, "9"));
  EXPECT_TRUE(isNote({"role", "doc-noteref"}, "9", false, true, "note9.xhtml"));
  EXPECT_TRUE(isNote({"epub:type", "z3998:x noteref"}, "see the note"));
  EXPECT_FALSE(isNote({"role", "doc-backlink"}, "9", true));
  EXPECT_FALSE(isNote({"epub:type", "referrer"}, "[9]"));
}

TEST(NoteLink, SuperscriptAndNoteMarksCount) {
  EXPECT_TRUE(isNote({}, "9", true));
  EXPECT_TRUE(isNote({}, "a", true));
  for (const char* mark : {"[12]", " [ 3 ]", "*", "**", "†", "*2", "＊1", "※１", "注3", "（注3）", "［十二］",
                           "［一〇］", "(注1)", "(※1)", "注1)", "¹²", "訳注1", "각주2"}) {
    EXPECT_TRUE(isNote({}, mark)) << mark;
  }
}

TEST(NoteLink, OtherLinksDoNot) {
  for (const char* text :
       {"9", "Chapter 2", "注意", "(1)", "（1）", "（一）", "【一】", "一", "[Map]", "", "*Map", "[1984]"}) {
    EXPECT_FALSE(isNote({}, text)) << text;
  }
  EXPECT_FALSE(isNote({}, "a long superscript", true));
  EXPECT_FALSE(isNote({}, "9", true, true));  // the way back, in front of the note
  EXPECT_FALSE(isNote({}, "[9]", false, true));
  EXPECT_FALSE(isNote({}, "9", true, false, "chapter2.xhtml"));
}
