#include <gtest/gtest.h>

#include <string>

#include "Epub.h"
#include "activities/reader/FootnoteTextExtractor.h"

namespace {
const std::string CACHED = "/cache/html/1.html";
const std::string NOTES = "<html><body><p id=\"n1\">The first note.</p><p id=\"n2\">The second note.</p></body></html>";

class FootnoteTextTest : public ::testing::Test {
 protected:
  void SetUp() override {
    FootnoteText::releaseStaging();
    fake::reset();
    book.notes = NOTES;
  }
  bool extract(const std::string& id) { return FootnoteText::extract(book, 0, "notes.xhtml#" + id, text); }
  Epub book;
  std::string text;
};
}  // namespace

TEST_F(FootnoteTextTest, ReadsTheCachedChapter) {
  fake::addFile(CACHED, NOTES);
  ASSERT_TRUE(extract("n2"));
  EXPECT_EQ(text, "The second note.");
  EXPECT_EQ(book.unpacked, 0);
}

TEST_F(FootnoteTextTest, ReadsTheBookWhenTheCachedChapterCannotBeRead) {
  fake::addFile(CACHED, NOTES);
  fake::unreadable = CACHED;
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, "The first note.");
  ASSERT_TRUE(extract("n2"));
  EXPECT_EQ(text, "The second note.");
  EXPECT_EQ(book.unpacked, 1);  // the notes of one chapter share the temp file
  EXPECT_TRUE(fake::has(CACHED));
  FootnoteText::releaseStaging();
  EXPECT_FALSE(fake::has("/cache/fn_tmp.html"));
}

TEST_F(FootnoteTextTest, ReadsTheBookWhenTheCachedChapterDoesNotOpen) {
  fake::addFile(CACHED, NOTES);
  fake::unopenable = CACHED;
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, "The first note.");
}

TEST_F(FootnoteTextTest, AMissingNoteIsNotReadTwice) {
  fake::addFile(CACHED, NOTES);
  EXPECT_FALSE(extract("n3"));
  EXPECT_EQ(book.unpacked, 0);
}

TEST_F(FootnoteTextTest, FailsWhenTheCardReadsNothing) {
  fake::addFile(CACHED, NOTES);
  fake::failReads = true;
  EXPECT_FALSE(extract("n1"));
  EXPECT_EQ(book.unpacked, 1);
}
