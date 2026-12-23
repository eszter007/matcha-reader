#include <Arduino.h>
#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#include "Epub/ParserRules.h"
#include "Epub/parsers/AnchorTextOffset.h"
#include "Epub/parsers/ChapterHtmlReader.h"
#include "test/ScopedTempDir.h"

namespace {

using Status = ChapterHtmlReader::Status;
using Events = std::vector<std::string>;

// Writes down what the reader reports: "<p", "text@offset", "p>".
class ChapterHtmlReaderTest : public ::testing::Test, protected ChapterHtmlReader::Handler {
 protected:
  ChapterHtmlReaderTest() { hostMillisStep = 1; }
  ~ChapterHtmlReaderTest() override { hostMillisStep = 0; }

  ChapterHtmlReader reader{*this, "TEST"};
  Events events;
  ScopedTempDir dir;

  bool openElement(const char* name, const char** atts) override {
    events.push_back(std::string("<") + name + std::to_string(reader.depth()));
    return parser_rules::attribute(atts, "hidden") == nullptr;
  }
  void passElement(const char* name, const char**, const bool insideLeftOut) override {
    events.push_back(std::string(insideLeftOut ? "inside " : "never ") + name);
  }
  void closeElement(const char* name, const bool leftOut) override {
    events.push_back(name + std::to_string(reader.depth()) + (leftOut ? " left out>" : ">"));
  }
  void text(const std::string_view text, const uint32_t offset, const bool counted) override {
    events.push_back(std::string(text) + (counted ? "@" + std::to_string(offset) : ""));
    if (text == endSliceAfter) reader.limitSlice(1, nullptr);  // a time long past
  }
  std::string endSliceAfter;

  void open(const std::string& html) {
    const std::string path = (dir.path() / "chapter.html").string();
    std::ofstream(path, std::ios::binary) << html;
    events.clear();
    ASSERT_TRUE(reader.open(path));
  }
  Status readToEnd() {
    Status status;
    while ((status = reader.step()) == Status::More) {
    }
    return status;
  }
  Events body(const std::string& html) {
    open("<html><body>" + html + "</body></html>");
    EXPECT_EQ(readToEnd(), Status::Done);
    EXPECT_GE(events.size(), 4u);
    return {events.begin() + 2, events.end() - 2};
  }
};

TEST_F(ChapterHtmlReaderTest, CountsTheTextOfTheBody) {
  open("<html><head><title>t</title></head><BODY>\xE4\xB8\x80 a<b>b</b>&nbsp;c</BODY>\n</html>");
  EXPECT_EQ(readToEnd(), Status::Done);
  EXPECT_EQ(events, (Events{"<html0", "never head", "inside title", "head1 left out>", "<body1", "\xE4\xB8\x80 a@0",
                            "<b2", "b@3", "b2>", "\xC2\xA0@4", "c@5", "body1>", "\n", "html0>"}));
  EXPECT_EQ(reader.textOffset(), 6u);
  EXPECT_EQ(reader.readableChars(), 4u);
  EXPECT_EQ(reader.bodyStartByte(), 35u);
}

TEST_F(ChapterHtmlReaderTest, TextThatIsLeftOutIsNotCounted) {
  EXPECT_EQ(body("a<p hidden=\"\">x<i>y</i>&amp;</p>b<span role=\"doc-pagebreak\">12</span>c"),
            (Events{"a@0", "<p2", "inside i", "p2 left out>", "b@1", "never span", "span2 left out>", "c@2"}));
  EXPECT_EQ(reader.textOffset(), 3u);
}

TEST_F(ChapterHtmlReaderTest, PageNumbersAreLeftOutInTablesAndAsPictures) {
  body("<table><tr><td>a<div epub:type=\"pagebreak\">12</div>b<img role=\"doc-pagebreak\"/></td></tr></table>c");
  EXPECT_EQ(reader.textOffset(), 3u);
}

// A chapter without <html> shows its first part.
TEST_F(ChapterHtmlReaderTest, ASecondOutermostElementIsIgnored) {
  open("<body>one</body><body>two</body>");
  EXPECT_EQ(readToEnd(), Status::Done);
  EXPECT_EQ(reader.textOffset(), 3u);
}

TEST_F(ChapterHtmlReaderTest, FuriganaIsCountedButNotReadable) {
  body("<ruby>ab<rp>(</rp><rt>c<i>d</i></rt><rp>)</rp></ruby>e");
  EXPECT_EQ(reader.textOffset(), 5u);
  EXPECT_EQ(reader.readableChars(), 3u);
}

TEST_F(ChapterHtmlReaderTest, TextAfterTheEndOfTheHtmlIsIgnored) {
  open("<html><body>a</body></html><p>b</p>");
  EXPECT_EQ(readToEnd(), Status::Done);
  EXPECT_TRUE(reader.done());
  EXPECT_EQ(reader.textOffset(), 1u);
  open("<html><body>a</b></body></html>");
  EXPECT_EQ(readToEnd(), Status::Error);
}

// The slice ends at the tag after the text, and the rest of the part is not lost.
TEST_F(ChapterHtmlReaderTest, ASuspendedPartGoesOn) {
  open("<html><body><p>a</p><p>b</p></body></html>");
  endSliceAfter = "a";
  EXPECT_EQ(readToEnd(), Status::Suspended);
  EXPECT_TRUE(reader.suspended());
  EXPECT_FALSE(reader.done());
  EXPECT_EQ(events.back(), "p2>");
  EXPECT_LT(reader.bytesParsed(), reader.totalBytes());
  EXPECT_EQ(readToEnd(), Status::Done);
  EXPECT_FALSE(reader.suspended());
  EXPECT_EQ(events, (Events{"<html0", "<body1", "<p2", "a@0", "p2>", "<p2", "b@1", "p2>", "body1>", "html0>"}));
}

// A slice that is over before the DOCTYPE is fed in does not lose it: the entity needs it.
TEST_F(ChapterHtmlReaderTest, NoSliceEndsInTheProlog) {
  open("<?xml version=\"1.0\"?><html><body>&nbsp;</body></html>");
  reader.limitSlice(1, nullptr);
  Status status;
  do {
    status = reader.step();
  } while (status == Status::More || status == Status::Suspended);
  EXPECT_EQ(status, Status::Done);
  EXPECT_EQ(reader.textOffset(), 1u);
}

// Links to a <span id> open the page of the first character drawn at or after it.
TEST_F(ChapterHtmlReaderTest, FindsTheTextOffsetOfAnId) {
  const std::string path = (dir.path() / "notes.html").string();
  std::ofstream(path, std::ios::binary)
      << "<html><head><title>x</title></head><body>ab<span id=\"fn1\">\n <p>c&nbsp;d</p></span>"
         "<p hidden=\"\">zz<i id=\"gone\"/></p><span id=\"fn2\">\xEF\xBB\xBF"
         "e</span><span id=\"end\"/></body></html>";
  EXPECT_EQ(findAnchorTextOffset(path, "fn1"), 4u);
  EXPECT_EQ(findAnchorTextOffset(path, "fn2"), 8u);
  EXPECT_EQ(findAnchorTextOffset(path, "gone"), 8u);
  EXPECT_FALSE(findAnchorTextOffset(path, "end").has_value());
  EXPECT_FALSE(findAnchorTextOffset(path, "missing").has_value());
  EXPECT_FALSE(findAnchorTextOffset(path + ".none", "fn1").has_value());
}

}  // namespace
