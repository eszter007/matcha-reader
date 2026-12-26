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

TEST_F(FootnoteTextTest, LeavesOutTheNumberAndTheWayBack) {
  book.notes =
      "<html><body><ol><li id=\"n1\"><div><div hidden=\"hidden\"><p><a href=\"c.xhtml#r1\">1</a></p></div>"
      "<div><p>First line.</p><p>Second line.</p></div></div></li>"
      "<li id=\"n2\"><p>Ibid. <a role=\"doc-backlink\" href=\"c.xhtml#r2\">back</a></p></li>"
      "<li id=\"n3\"><p>Ib.</p></li></ol></body></html>";
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, "First line. Second line.");
  ASSERT_TRUE(extract("n2"));
  EXPECT_EQ(text, "Ibid.");
  // A short list item is the whole note, not a marker in front of one.
  ASSERT_TRUE(extract("n3"));
  EXPECT_EQ(text, "Ib.");
}

TEST_F(FootnoteTextTest, AMarkerInFrontOfTheNoteBringsItsParagraph) {
  book.notes =
      "<html><body><p><a id=\"n1\" role=\"doc-backlink\" href=\"c.xhtml#r1\">1</a> The note.</p></body></html>";
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, "1 The note.");
}

TEST_F(FootnoteTextTest, AShortNoteDoesNotBringTheNextOne) {
  book.notes =
      "<html><body><p id=\"n1\"><a epub:type=\"backlink\" href=\"c.xhtml#r1\">1.</a> Ibid.</p><p id=\"n2\">Other.</p>"
      "</body></html>";
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, "Ibid.");
}

TEST_F(FootnoteTextTest, WhatStandsAroundTheNumberIsNotTheNote) {
  book.notes =
      "<html><body><p><span id=\"n1\"><a role=\"doc-backlink\" href=\"c.xhtml#r1\">1</a>.</span> The "
      "note.</p></body></html>";
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, ". The note.");
}

TEST_F(FootnoteTextTest, AWideMarkerBringsTheNoteBehindIt) {
  book.notes =
      "<html><body><p><span id=\"n1\">［<a role=\"doc-backlink\" href=\"c.xhtml#r1\">1</a>］</span>前の注です。</p>"
      "<div><p id=\"n2\">［2］</p><p>次の注です。</p></div></body></html>";
  ASSERT_TRUE(extract("n1"));
  EXPECT_EQ(text, "［］前の注です。");
  ASSERT_TRUE(extract("n2"));
  EXPECT_EQ(text, "［2］ 次の注です。");
}
