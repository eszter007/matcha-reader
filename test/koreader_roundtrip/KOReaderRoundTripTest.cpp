#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ChapterXPathResolver.h"
#include "VisibleTextStreamer.h"

namespace {
std::shared_ptr<Epub> epubWith(std::string xhtml) {
  std::vector<std::string> spine;
  spine.push_back(std::move(xhtml));
  return std::make_shared<Epub>(std::move(spine));
}

// The property that makes KOSync positions survive a round trip: an anchor produced from a visible
// offset must resolve back to that same offset. The upload side (ChapterXPathResolver) and the
// download side (ParagraphStreamer) are independent scanners, so this is the only thing that keeps
// their counting rules honest.
void expectRoundTrip(const std::string& xhtml, const uint32_t offset) {
  const auto epub = epubWith(xhtml);
  const std::string xpath = ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, offset);
  ASSERT_FALSE(xpath.empty()) << "no anchor for offset " << offset;

  const auto resolved = koreader_sync::resolveXPathVisibleOffset(xhtml, xpath);
  ASSERT_TRUE(resolved.has_value()) << "anchor " << xpath << " did not resolve back";
  EXPECT_EQ(*resolved, offset) << "anchor " << xpath;
}
}  // namespace

TEST(KOReaderRoundTrip, PlainNestedParagraphs) {
  const std::string doc = "<html><body><div><p>Alpha bravo</p><p>Charlie delta</p></div></body></html>";

  expectRoundTrip(doc, 0);
  expectRoundTrip(doc, 6);
  expectRoundTrip(doc, 11);
  expectRoundTrip(doc, 15);
}

TEST(KOReaderRoundTrip, TextAfterInlineMarkup) {
  const std::string doc = "<html><body><p>Second <em>nested</em> tail</p></body></html>";

  expectRoundTrip(doc, 0);
  expectRoundTrip(doc, 8);
  expectRoundTrip(doc, 14);
}

TEST(KOReaderRoundTrip, TextAfterComment) {
  const std::string doc = "<html><body><p>before<!--note-->after</p></body></html>";

  expectRoundTrip(doc, 6);
  expectRoundTrip(doc, 8);
}

TEST(KOReaderRoundTrip, TextAfterProcessingInstruction) {
  const std::string doc = "<html><body><p>before<?marker?>after</p></body></html>";

  expectRoundTrip(doc, 7);
}

TEST(KOReaderRoundTrip, TextInAndAfterCdata) {
  const std::string doc = "<html><body><p>before<![CDATA[middle]]>after</p></body></html>";

  expectRoundTrip(doc, 7);
  expectRoundTrip(doc, 13);
}

TEST(KOReaderRoundTrip, TextAfterHiddenAndPagebreakSubtrees) {
  const std::string doc =
      R"(<html><body><p>Alpha</p><p hidden="">Skipped</p><span epub:type="pagebreak">99</span><p>Bravo</p></body></html>)";

  expectRoundTrip(doc, 5);
  expectRoundTrip(doc, 8);
}

TEST(KOReaderRoundTrip, SurvivesDoctypeAndSelfClosingTags) {
  const std::string doc =
      "<?xml version=\"1.0\"?><!DOCTYPE html><html><body><p>Alpha<br />bravo</p><img src=\"x.png\" />"
      "<p>Charlie</p></body></html>";

  expectRoundTrip(doc, 0);
  expectRoundTrip(doc, 5);
  expectRoundTrip(doc, 10);
}

TEST(KOReaderRoundTrip, CdataContainingBrackets) {
  const std::string doc = "<html><body><p>a<![CDATA[b]c]]>d</p></body></html>";

  expectRoundTrip(doc, 0);
  expectRoundTrip(doc, 4);
}

TEST(KOReaderRoundTrip, NonVisibleSubtreesAreNotCounted) {
  const std::string doc =
      "<html><head><title>Title</title></head><body><style>p{color:red}</style><p>Alpha</p></body></html>";

  expectRoundTrip(doc, 0);
  expectRoundTrip(doc, 4);
}

// An HTML entity counts as the characters it stands for, with and without a DOCTYPE that declares it.
TEST(KOReaderRoundTrip, TextAfterEntities) {
  const std::string body =
      "<html><head><title>x&nbsp;</title></head><body><p>A&nbsp;b &mdash; c&unknown;</p><p>&nbsp;</p>"
      "<p>Charlie &amp; delta</p></body></html>";
  const std::string anchor = "/body/DocFragment[1]/body/p[3]/text()[1].0";
  for (const char* doctype :
       {"", "<!DOCTYPE html>", "<?xml version=\"1.0\"?>\n<!DOCTYPE html>\n",
        "<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" \"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">"}) {
    SCOPED_TRACE(doctype);
    const std::string doc = doctype + body;
    for (const uint32_t offset : {0u, 1u, 2u, 4u, 6u, 17u, 25u, 27u}) expectRoundTrip(doc, offset);
    // A, the space, b, the dash with its spaces, c, the unknown name as written, and the second paragraph's space.
    EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epubWith(doc), 0, 17), anchor);
    EXPECT_EQ(ChapterXPathResolver::findXPathForParagraph(epubWith(doc), 0, 3), "/body/DocFragment[1]/body/p[3]");
    EXPECT_FALSE(ChapterXPathResolver::findXPathForProgress(epubWith(doc), 0, 1.0f).empty());
  }
}
