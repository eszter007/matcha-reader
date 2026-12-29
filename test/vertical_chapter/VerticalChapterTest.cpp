// Vertical chapters through the whole build: HTML and CSS in, the saved pages read back.
#include <Epub.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/VerticalSection.h>
#include <Epub/blocks/ImageBlock.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "activities/reader/VerticalClipCells.h"
#include "activities/reader/VerticalTextSearch.h"
#include "test/ScopedTempDir.h"

// The images of these chapters are smaller than the page.
void ImageBlock::fitWithin(int, int, int&, int&) {}

namespace {

// 10 columns of 10 cells.
constexpr uint16_t VIEWPORT_W = 400;
constexpr uint16_t VIEWPORT_H = 200;

class VerticalChapter : public testing::Test {
 protected:
  void build(const std::string& body, const std::string& css = {}, const uint16_t width = VIEWPORT_W,
             const uint32_t anchor = UINT32_MAX) {
    ReaderRenderSpec spec;
    prepare(body, css, width, anchor, spec);
    ASSERT_TRUE(section->createSectionFile(spec));
  }

  // The chapter and its section, ready to build.
  void prepare(const std::string& body, const std::string& css, const uint16_t width, const uint32_t anchor,
               ReaderRenderSpec& spec) {
    epub = std::make_shared<Epub>();
    epub->cachePath = (dir.path() / cacheName).string();
    std::filesystem::create_directories(epub->cachePath);
    epub->html = "<html><head><title>t</title></head><body" + bodyAttributes + ">" + body + "</body></html>";
    styles = std::make_unique<CssParser>(epub->cachePath);
    if (!css.empty()) {
      const std::string path = (dir.path() / "s.css").string();
      HalFile out;
      ASSERT_TRUE(out.open(path.c_str(), "wb"));
      out.write(css.data(), css.size());
      out.close();
      HalFile in;
      ASSERT_TRUE(in.open(path.c_str(), "rb"));
      ASSERT_TRUE(styles->loadFromStream(in));
      ASSERT_TRUE(styles->saveToCache());
    }
    epub->css = styles.get();
    spec.viewportWidth = width;
    spec.viewportHeight = viewportHeight;
    section = std::make_unique<VerticalSection>(epub, 0, renderer);
    if (anchor != UINT32_MAX) section->setAnchor(anchor, false, nullptr);
  }

  // Each column as "row:text", a marker in brackets with its own row: "[0:1]2:牛乳". Pages end with "|".
  std::vector<std::string> columns() {
    std::vector<std::string> out;
    for (int i = 0; i < section->pageCount; i++) {
      const VerticalPage* page = section->getPage(i);
      int column = -1;
      bool text = false;
      for (const VerticalGlyph& g : page->glyphs) {
        if (g.column != column) {
          out.emplace_back();
          column = g.column;
          text = false;
        }
        std::string& line = out.back();
        if (g.renderKind == VerticalGlyph::ListMarker) {
          line += "[" + std::to_string(g.row) + ":" + page->glyphText(g) + "]";
          continue;
        }
        if (!text) line += std::to_string(g.row) + ":";
        text = true;
        if (g.codepoint != 0) {
          utf8AppendCodepoint(g.codepoint, line);
        } else {
          line += page->glyphText(g);
        }
      }
      if (i + 1 < section->pageCount) out.emplace_back("|");
    }
    return out;
  }

  ScopedTempDir dir;
  std::string bodyAttributes;
  std::string cacheName;  // a folder of its own for each book of a test
  uint16_t viewportHeight = VIEWPORT_H;
  GfxRenderer renderer;
  std::shared_ptr<Epub> epub;
  std::unique_ptr<CssParser> styles;
  std::unique_ptr<VerticalSection> section;
};

using Columns = std::vector<std::string>;

}  // namespace

// Whichever card read fails, a chapter is never saved with a part of its styles missing.
TEST_F(VerticalChapter, AFailedReadOfTheStylesSavesNoChapter) {
  constexpr const char* BODY = "<style>.b{margin-top:3em}</style><p class=\"a\">一</p><p class=\"b\">二</p>";
  constexpr const char* CSS = ".a{margin-top:2em}";
  int failed = 0;
  for (int reads = 0; reads < 80; reads++) {
    SCOPED_TRACE(reads);
    cacheName = std::to_string(reads);
    ReaderRenderSpec spec;
    prepare(BODY, CSS, VIEWPORT_W, UINT32_MAX, spec);
    HalFileTest::readsUntilFailure = reads;
    const bool built = section->createSectionFile(spec);
    HalFileTest::readsUntilFailure = -1;
    if (built) {
      EXPECT_EQ(columns(), (Columns{"2:一", "3:二"}));
    } else {
      failed++;
    }
  }
  EXPECT_GT(failed, 0);
  EXPECT_LT(failed, 80);
}

TEST_F(VerticalChapter, ListItemsHaveNumbersAndBullets) {
  build("<p>前</p><ol><li>牛乳</li><li>本</li></ol><ul><li>梨</li></ul><p>後</p>");
  EXPECT_EQ(columns(), (Columns{"0:前", "[0:1]2:牛乳", "[0:2]2:本", "[0:•]1:梨", "0:後"}));
}

TEST_F(VerticalChapter, TheColumnsOfAnItemHangBelowItsMarker) {
  build("<ol><li>あいうえおかきくけこさ<p>しす</p></li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:あいうえおかきく", "2:けこさ", "2:しす"}));
}

TEST_F(VerticalChapter, AnItemThatEndsAtTheFootLeavesNoEmptyColumn) {
  build(
      "<ol><li>あいうえおかきく</li><li>け</li></ol><p>あいうえおかきくけこ</p><ul><li>あいうえおかきくけ</li></"
      "ul><p>後</p>");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:あいうえおかきく", "[0:2]2:け", "0:あいうえおかきくけこ",
                                "[0:•]1:あいうえおかきくけ", "0:後"}));
  const VerticalPage* page = section->getPage(0);
  EXPECT_EQ(page->glyphs.back().column, 4);
}

TEST_F(VerticalChapter, NestedListsStepInAndTheOuterOneCountsOn) {
  build("<ol><li>外<ul><li>中<ul><li>奥</li></ul></li></ul>続</li><li>次</li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:外", "[2:•]3:中", "[3:•]4:奥", "2:続", "[0:2]2:次"}));
}

TEST_F(VerticalChapter, AListCanStartAtAnyNumber) {
  build("<ol start=\"9\"><li>九</li><li value=\"20\">二十</li><li>次</li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:9]2:九", "[0:20]2:二十", "[0:21]2:次"}));
}

TEST_F(VerticalChapter, AHiddenListChangesNoNumber) {
  build("<ol><li>一<ul hidden=\"hidden\"><li>隠</li></ul></li><li hidden=\"hidden\">隠</li><li>二</li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:一", "[0:2]2:二"}));
}

TEST_F(VerticalChapter, TheBookChoosesTheMarker) {
  build(
      "<ul class=\"none\"><li>無<ul class=\"none\"><li>内</li></ul></li></ul>"
      "<ol class=\"c\"><li>丸</li><li class=\"s\">角</li><li style=\"list-style-type:decimal\">数</li></ol>",
      ".none{list-style-type:none} ol.c{list-style-type:circle} .s{list-style-type:square}");
  EXPECT_EQ(columns(), (Columns{"0:無", "1:内", "[0:○]1:丸", "[0:■]1:角", "[0:1]2:数"}));
}

// Letters and roman numerals are in one cell, as digits are.
TEST_F(VerticalChapter, LettersAndRomanNumeralsAreOneCell) {
  build(
      "<ol class=\"a\"><li>一</li><li>二</li></ol><ol style=\"list-style-type:upper-roman\" "
      "start=\"4\"><li>四</li></ol>"
      "<ol style=\"list-style-type:lower-greek\"><li>α</li></ol>",
      ".a{list-style-type:lower-alpha}");
  EXPECT_EQ(columns(), (Columns{"[0:a]2:一", "[0:b]2:二", "[0:IV]2:四", "[0:α]2:α"}));
  // A font without Greek letters counts in numbers.
  renderer.greekFont = false;
  cacheName = "nogreek";
  build("<ol style=\"list-style-type:lower-greek\"><li>α</li><li>β</li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:α", "[0:2]2:β"}));
}

TEST_F(VerticalChapter, JapaneseNumbersGoDownTheColumn) {
  build(
      "<ol class=\"j\" start=\"10\"><li>十</li><li><ol class=\"k\"><li>中</li></ol></li></ol>"
      "<ol style=\"list-style-type:hiragana\"><li>あ</li></ol>",
      ".j{list-style-type:japanese-informal} .k{list-style-type:katakana-iroha}");
  EXPECT_EQ(columns(), (Columns{"[0:十]2:十", "[0:十][1:一][3:イ]5:中", "[0:あ]2:あ"}));
  // Kana have no zero: item 0 is the digit.
  cacheName = "zero";
  build("<ol style=\"list-style-type:hiragana\" start=\"0\"><li>あ</li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:0]2:あ"}));
  const VerticalPage& page = *section->getPage(0);
  EXPECT_EQ(page.glyphTextStr(page.glyphs.front()), "0");
}

// What the page glyph snapshot keeps of a page: "style:text" for each style in the order met.
std::string drawnCharacters(const VerticalPage& page, const bool furigana) {
  std::string out;
  PageTextExtractor::forEachVerticalPageCharacter(
      page, furigana,
      [](void* ctx, const uint8_t style, const uint32_t codepoint) {
        auto& text = *static_cast<std::string*>(ctx);
        text += std::to_string(style) + ":";
        utf8AppendCodepoint(codepoint, text);
        text += " ";
      },
      &out);
  return out;
}

TEST_F(VerticalChapter, AGlyphSnapshotHasTheListNumbersWithAndWithoutFurigana) {
  build("<ol><li><ruby>本<rt>ほん</rt></ruby></li><li><b>二</b></li></ol><ul><li>梨</li></ul>");
  const VerticalPage& page = *section->getPage(0);
  EXPECT_EQ(drawnCharacters(page, false), "0:1 0:本 0:2 1:二 0:梨 ");
  EXPECT_EQ(drawnCharacters(page, true), "0:1 0:本 0:ほ 0:ん 0:ほ 0:ん 0:2 1:二 0:梨 ");
}

TEST_F(VerticalChapter, AMarkerStaysWithTheFirstTextOfItsItem) {
  build(
      "<ol><li>\n <p>\n "
      "段</p></li><li><ol><li>内</li></ol></li><li></li><li><ruby>学<rt>がっこうう</rt>校<rt>こ</rt></ruby></li></ol>");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:段", "[0:2][2:1]4:内", "[0:3]", "[0:4]2:学校"}));
  // The compound has one reading over both characters, as outside a list.
  const VerticalPage* page = section->getPage(0);
  EXPECT_TRUE(page->glyphs.back().style & EpdFontFamily::RUBY_CONTINUE);
}

TEST_F(VerticalChapter, AMarkerComesBeforeAnImageThatOpensTheItem) {
  build("<ul><li><img src=\"a.png\"/>絵</li><li>文</li></ul>");
  const VerticalPage* page = section->getPage(0);
  ASSERT_EQ(page->glyphs.size(), 5u);
  EXPECT_EQ(page->glyphs[0].renderKind, VerticalGlyph::ListMarker);
  EXPECT_TRUE(VerticalParsedText::isImageMarker(page->glyphs[1].codepoint));
  EXPECT_EQ(page->glyphs[2].codepoint, U'絵');
  EXPECT_EQ(page->glyphs[2].row, 1);
  EXPECT_EQ(page->glyphs[3].renderKind, VerticalGlyph::ListMarker);
}

// An image of 20 px on a page of 400 sits among the columns; on one of 40 it has a page of its own.
TEST_F(VerticalChapter, AnImagePageLeavesNoPageWithOnlyItsMarker) {
  const std::string html = "<ul><li><img src=\"a.png\"/></li><li><img src=\"b.png\"/></li></ul>";
  build(html, {}, 40);
  ASSERT_EQ(section->pageCount, 2);
  EXPECT_TRUE(section->getPage(0)->isImagePage());
  EXPECT_TRUE(section->getPage(1)->isImagePage());

  // Laid out again from the image the reader is on, as after a change of font size.
  build(html, {}, 40, 0);
  EXPECT_EQ(section->pageCount, 2);
}

TEST_F(VerticalChapter, EveryItemOfALongListKeepsItsNumber) {
  std::string body = "<ol>";
  for (int i = 1; i <= 120; i++) {
    body += "<li>";
    for (int k = 0; k < 1 + i % 4; k++) body += "字";
    body += "</li>";
  }
  build(body + "</ol>");
  Columns expected;
  for (int i = 1; i <= 120; i++) {
    std::string line = "[0:" + std::to_string(i) + "]2:";
    for (int k = 0; k < 1 + i % 4; k++) line += "字";
    expected.push_back(line);
  }
  Columns got;
  for (const std::string& line : columns()) {
    if (line != "|") got.push_back(line);
  }
  EXPECT_EQ(got, expected);
}

TEST_F(VerticalChapter, OnlyTheFirstLineOfAParagraphIsIndented) {
  build("<h1>題</h1><p>一<br/>二<br/><b>三</b></p><p>四</p><div>五<br/><p>六</p>七</div>",
        "p{text-indent:2em} div{text-indent:1em}");
  EXPECT_EQ(columns(), (Columns{"0:題", "2:一", "0:二", "0:三", "2:四", "1:五", "2:六", "1:七"}));
}

TEST_F(VerticalChapter, ASpanWithDisplayBlockHasColumnsOfItsOwn) {
  constexpr const char* CSS =
      "h1 span,.b{display:block} p{text-indent:1em} .f{display:block;float:right}"
      " .m{display:block;margin-top:2em}";
  build(
      "<h1><span>第一章</span><span>題</span></h1><p>一<span class=\"b\">二</span>三</p>"
      "<p><span class=\"f\">四</span>五</p><p>六<span class=\"m\">七</span>八</p>",
      CSS);
  EXPECT_EQ(columns(), (Columns{"0:第一章", "0:題", "1:一", "1:二", "0:三", "1:四五", "1:六", "3:七", "0:八"}));
}

TEST_F(VerticalChapter, ALineBreakKeepsTheIndentOfAListItem) {
  build("<ol><li>一<br/>二</li></ol>", "li{text-indent:2em}");
  EXPECT_EQ(columns(), (Columns{"[0:1]2:一", "2:二"}));
}

TEST_F(VerticalChapter, TheFirstParagraphOfAChapterIsIndented) {
  build("<p>一</p><p>二</p>", "p{text-indent:1em}");
  EXPECT_EQ(columns(), (Columns{"1:一", "1:二"}));
}

// 40 px wide, so the image has a page of its own.
TEST_F(VerticalChapter, TheFirstParagraphAfterAnImagePageIsIndented) {
  build("<p>一</p><img src=\"a.png\"/><p>二</p>", "p{text-indent:1em}", 40);
  EXPECT_EQ(columns(), (Columns{"1:一", "|", "|", "1:二"}));
}

// Against the same block without text-indent: the same columns, one row further down.
TEST_F(VerticalChapter, TextIndentInAStyledBlockOpensNoColumnOfItsOwn) {
  constexpr const char* BODY = "<div class=\"s\"><p>一</p><p>二</p></div><p class=\"t\">三</p><p class=\"t\">四</p>";
  int i = 0;
  for (const char* css : {".t{margin-top:2em}", ".t{margin-right:1em}", ".s{margin-top:3em}", ".s{margin-right:1em}",
                          ".t{border:1px solid}", ".s{border:1px solid;margin-top:1em}"}) {
    SCOPED_TRACE(css);
    cacheName = std::to_string(i++);
    build(BODY, css);
    const std::vector<VerticalGlyph> plain = section->getPage(0)->glyphs;
    cacheName = std::to_string(i++);
    build(BODY, std::string(css) + " p{text-indent:1em}");
    const std::vector<VerticalGlyph>& indented = section->getPage(0)->glyphs;
    EXPECT_EQ(indented.front().column, 0);
    ASSERT_EQ(indented.size(), plain.size());
    for (size_t g = 0; g < plain.size(); g++) {
      EXPECT_EQ(indented[g].column, plain[g].column) << g;
      EXPECT_EQ(indented[g].row, plain[g].row + 1) << g;
    }
  }
}

// 一 is in column 0: the column of 二 tells the blank columns before it.
TEST_F(VerticalChapter, EmptyLinesAreBlankColumns) {
  struct Case {
    const char* body;
    int column;
  };
  const Case cases[] = {
      // Line breaks in a row: the first ends the line, each further one leaves a blank column.
      {"<p>一<br/>二</p>", 1},
      {"<p>一<br/><br/>二</p>", 2},
      {"<p>一<br/>\n  <br/>\n  二</p>", 2},
      {"<p>一<br/><br/><br/>二</p>", 3},
      {"<p>一<br/><br/></p><p>二</p>", 2},
      // Newlines and spaces of the source are no lines.
      {"<p>一<br/>\n二</p>", 1},
      {"<p>一<br/>\n    二\n  </p>\n", 1},
      {"<p>一<br/></p>\n<p>二</p>", 1},
      {"<p>一\n  </p>\n  <p>二</p>", 1},
      // A line break alone between two paragraphs, as in horizontal books.
      {"<p>一</p><p><br/></p><p>二</p>", 2},
      {"<p>一</p>\n<br/>\n<p>二</p>", 2},
      {"<p>一</p><br/><br/><p>二</p>", 3},
      // Every kind of space in a paragraph of its own.
      {"<p>一</p><p>&nbsp;</p><p>二</p>", 2},
      {"<p>一</p><p>\n  &nbsp;\n  </p><p>二</p>", 2},
      {"<p>一</p><p><b>&nbsp;</b></p><p>二</p>", 2},
      {"<p>一</p><p>&#160;</p><p>二</p>", 2},
      {"<p>一</p><p>&#12288;</p><p>二</p>", 2},
      {"<p>一<br/>&nbsp;<br/>二</p>", 2},
      {"<p>一&nbsp;</p><p>&nbsp;二</p>", 1},
  };
  int i = 0;
  for (const char* css : {"", "p{text-indent:1em}", "p{margin-top:2em}", "div{margin-top:3em}"}) {
    for (const Case& c : cases) {
      SCOPED_TRACE(std::string(css) + " " + c.body);
      cacheName = std::to_string(i++);
      build(std::string("<div>") + c.body + "</div>", css);
      ASSERT_EQ(section->pageCount, 1);
      EXPECT_EQ(section->getPage(0)->glyphs.front().column, 0);
      EXPECT_EQ(section->getPage(0)->glyphs.back().column, c.column);
    }
  }
}

// A span with a margin of its own is set like a block, but the line and the paragraph around it go on.
TEST_F(VerticalChapter, AStyledSpanEndsNoLine) {
  const std::string css = ".m{margin-top:1em}";
  build("<p>文<span class=\"m\">字</span><br/></p><p>次</p>", css);
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 2);
  cacheName = "nbsp";
  build("<p>&nbsp;<span class=\"m\">文</span></p>", css);
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 0);
  cacheName = "indent";
  build("<p>一<br/><span class=\"m\">二</span>三</p>", css + " p{text-indent:2em}");
  EXPECT_EQ(columns(), (Columns{"2:一", "1:二", "0:三"}));
}

TEST_F(VerticalChapter, ASpaceBeforeAnImageIsNoBlankColumn) {
  build("<p>前</p><p>&nbsp;<img src=\"a.png\"/></p>");
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 1);
}

TEST_F(VerticalChapter, NoBlankColumnOpensAPage) {
  int i = 0;
  for (const char* blank : {"<br/>", "<br/><br/>", "<p>&nbsp;</p>", "<p><br/></p><p>&nbsp;</p>"}) {
    SCOPED_TRACE(blank);
    cacheName = std::to_string(i++);
    build(std::string(blank) + "<p>一</p>");
    EXPECT_EQ(section->getPage(0)->glyphs.front().column, 0);

    // Text that fills the two columns of the first page; then an image page. Neither leaves an empty page.
    cacheName = std::to_string(i++);
    build("<p>" + std::string("あいうえおかきくけこあいうえおかきくけこ") + "</p>" + blank + "<p>二</p>", {}, 80);
    EXPECT_EQ(columns(), (Columns{"0:あいうえおかきくけこ", "0:あいうえおかきくけこ", "|", "0:二"}));
    EXPECT_EQ(section->getPage(1)->glyphs.front().column, 0);

    cacheName = std::to_string(i++);
    build(std::string(blank) + "<img src=\"a.png\"/>" + blank + "<img src=\"b.png\"/>" + blank, {}, 40);
    EXPECT_EQ(section->pageCount, 2);
  }
}

// Saved highlights, bookmarks and reading positions hold text offsets. A <br>, a blank line and text-indent
// take no position, as in horizontal books.
TEST_F(VerticalChapter, ALineBreakTakesNoTextPosition) {
  int i = 0;
  for (const char* css : {"", "p{text-indent:1em}"}) {
    SCOPED_TRACE(css);
    cacheName = std::to_string(i++);
    build("<p>一<br/>二<br/><br/>三四五六七八九十あいうえおかきくけこさしすせそ</p><p>後</p>", css, 80);
    // Two columns on a page: 一 二 | 三… う… | す… 後
    ASSERT_EQ(section->pageCount, 3);
    EXPECT_EQ(section->getPage(0)->visibleTextOffset, 0u);
    EXPECT_EQ(section->getPage(1)->visibleTextOffset, 2u);
    EXPECT_EQ(section->getPage(2)->visibleTextOffset, 22u);

    cacheName = std::to_string(i++);
    build("<p>一<br/>二<br/>三<br/>四五</p>", css, VIEWPORT_W, 3);
    ASSERT_EQ(section->pageCount, 2);
    EXPECT_EQ(section->getPage(1)->glyphs.front().codepoint, U'四');
    EXPECT_EQ(section->getPage(1)->visibleTextOffset, 3u);
  }
}

// More text than one slice of a run holds (170 characters).
TEST_F(VerticalChapter, ALineBreakTakesNoTextPositionInALongRun) {
  std::string body = "<p>";
  for (int i = 0; i < 100; i++) body += "字字字<br/>";
  build(body + "</p>", "p{text-indent:1em}");
  for (int i = 0; i < section->pageCount; i++) {
    const VerticalPage* page = section->getPage(i);
    EXPECT_EQ(page->visibleTextOffset, static_cast<uint32_t>(i * 33)) << i;  // 11 columns
    for (size_t g = 0; g < page->glyphs.size(); g++) {
      EXPECT_EQ(page->glyphs[g].row, g % 3 + (i == 0 && g < 3 ? 1 : 0)) << i << " " << g;
    }
  }
}

// Past the 2048 bytes where a run is closed, too.
TEST_F(VerticalChapter, BlankLinesTakeNoTextPosition) {
  std::string body = "<p>";
  for (int i = 0; i < 100; i++) body += "字字字字字字字字字字<br/><br/>";
  build(body + "</p>", {}, 40);
  // A column of ten characters on each page.
  ASSERT_EQ(section->pageCount, 100);
  for (int i = 0; i < section->pageCount; i++) EXPECT_EQ(section->getPage(i)->visibleTextOffset, i * 10u) << i;
}

TEST_F(VerticalChapter, ABlankLineAtTheEndHidesNoPosition) {
  std::string body = "<p>";
  for (int i = 0; i < 40; i++) body += "字字字字字字字字字<br/>";
  build(body + "&nbsp;</p><p>後</p>", "p{text-indent:1em}", VIEWPORT_W, 342);
  // The page starts at line 38, where the saved position is.
  bool found = false;
  for (int i = 0; i < section->pageCount; i++) found |= section->getPage(i)->visibleTextOffset == 342u;
  EXPECT_TRUE(found);
}

TEST_F(VerticalChapter, AStyledDefinitionIsAParagraph) {
  build("<div><dl><dd>一<br/>二</dd><dd>三</dd><dd>&nbsp;</dd><dd>四</dd></dl></div>",
        "div{text-indent:2em} dd{margin-top:1em}");
  EXPECT_EQ(columns(), (Columns{"3:一", "1:二", "3:三", "3:四"}));
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 4);
}

TEST_F(VerticalChapter, TextAfterABlankLineKeepsItsSavedPosition) {
  std::string body = "<p><b>題<br/></b><br/>";
  for (int i = 0; i < 300; i++) body += "字";
  build(body + "</p><p>後</p>", {}, VIEWPORT_W, 100);
  bool found = false;
  for (int i = 0; i < section->pageCount; i++) found |= section->getPage(i)->visibleTextOffset == 100u;
  EXPECT_TRUE(found);
}

// A margin on an inline element, a <br> or an image ends no paragraph.
TEST_F(VerticalChapter, AStyledInlineElementEndsNoParagraph) {
  build("<p>一<br class=\"m\"/>二</p>", ".m{margin-top:1em}");
  ASSERT_EQ(section->getPage(0)->glyphs.size(), 2u);
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 1);

  cacheName = "image";
  build("<p>前</p><p>&nbsp;<img class=\"m\" src=\"a.png\"/></p>", ".m{margin-top:1em}");
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 1);

  cacheName = "sup";
  build("<p>一<br/>二<sup class=\"m\">三</sup>四</p>", "p{text-indent:2em} .m{margin-top:1em}");
  const VerticalPage* page = section->getPage(0);
  for (const auto& g : page->glyphs) {
    if (g.codepoint == U'四') EXPECT_EQ(g.row, 0);
  }
}

// Each row starts a column one cell above the row's further columns, with a gap of two cells between its cells.
TEST_F(VerticalChapter, ATableRowIsAColumnOfItsCells) {
  build(
      "<p>前</p><table><caption>題</caption><tr><th>駅</th><th>時</th></tr><tr><td>東京</td><td>八</td></tr></"
      "table>後");
  EXPECT_EQ(columns(), (Columns{"0:前", "0:題", "0:駅時", "0:東京八", "0:後"}));
  const auto& glyphs = section->getPage(0)->glyphs;
  EXPECT_EQ(glyphs[3].row, 3);  // 時
  EXPECT_EQ(glyphs[6].row, 4);  // 八
  EXPECT_EQ(glyphs[2].style & 1, 1);
  EXPECT_EQ(glyphs[4].style & 1, 0);
}

TEST_F(VerticalChapter, TheSourceLayoutOfATableChangesNothing) {
  int i = 0;
  for (const char* body :
       {"<table><tr><td>一</td><td>二</td></tr><tr><td>三</td><td>四</td></tr></table>",
        "<table>\n <tr>\n  <td>\n一\n</td>\n  <td>\n   二</td>\n </tr>\n <tr><td>三</td>\n<td>四</td></tr></table>",
        "<table><tbody><tr><td><p>一</p></td><td><div><p>二</p></div></td></tr>\n<tr><td>三<br/></td><td><br/>四</td></"
        "tr></tbody></table>",
        "<table><tr><td class=\"m\">一</td><td class=\"m\"><p class=\"m\">二</p></td></tr><tr "
        "class=\"m\"><td>三</td><td>四</td></tr></table>"}) {
    SCOPED_TRACE(body);
    cacheName = std::to_string(i++);
    build(body, ".m{margin-top:1em;border:1px solid;text-align:center}");
    EXPECT_EQ(columns(), (Columns{"0:一二", "0:三四"}));
    EXPECT_EQ(section->getPage(0)->glyphs[1].row, 3);
    EXPECT_TRUE(section->getPage(0)->boxes.empty());
  }
}

TEST_F(VerticalChapter, ALongTableRowHangs) {
  build("<table><tr><td>あいうえおかき</td><td>くけこさしすせそ</td></tr><tr><td>後</td></tr></table>");
  EXPECT_EQ(columns(), (Columns{"0:あいうえおかきく", "1:けこさしすせそ", "0:後"}));
}

TEST_F(VerticalChapter, AnEmptyCellLeavesItsGap) {
  build(
      "<table><tr><td></td><td>二</td></tr><tr><td>一</td><td></td><td>三</td></tr><tr><td></td></tr><tr><td>四</td></"
      "tr></table>");
  EXPECT_EQ(columns(), (Columns{"2:二", "0:一三", "0:四"}));
  EXPECT_EQ(section->getPage(0)->glyphs[2].row, 5);
  EXPECT_EQ(section->getPage(0)->glyphs[3].column, 2);
}

TEST_F(VerticalChapter, BlocksInACell) {
  build("<table><tr><td>一<p>二</p>三</td><td>四<br/>五</td></tr></table>");
  EXPECT_EQ(columns(), (Columns{"0:一", "1:二", "1:三四", "1:五"}));

  cacheName = "list";
  build("<table><tr><td>表</td><td><ol><li>甲</li><li>乙</li></ol></td><td>次</td></tr></table>");
  EXPECT_EQ(columns(), (Columns{"0:表[3:1]甲", "[1:2]3:乙次"}));

  cacheName = "nested";
  build("<table><tr><td>外<table><tr><td>中</td><td>内</td></tr></table>外</td><td>隣</td></tr></table>");
  EXPECT_EQ(columns(), (Columns{"0:外中内外", "1:隣"}));

  cacheName = "item";
  build("<ul><li><table><tr><td>一</td><td>二</td></tr></table></li><li>三</li></ul>");
  EXPECT_EQ(columns(), (Columns{"[0:•]1:一二", "[0:•]1:三"}));
}

TEST_F(VerticalChapter, ALinkInACellKeepsTheSpacesAroundIt) {
  build("<p>a <a href=\"x.xhtml\">b</a> c</p>", "", 2000);
  const Columns paragraph = columns();
  cacheName = "cell";
  build("<table><tr><td>a <a href=\"x.xhtml\">b</a> c</td></tr></table>", "", 2000);
  EXPECT_EQ(columns(), paragraph);
}

// The layout gets a chapter in batches of about 160 characters: the lengths move the end of one past the text.
TEST_F(VerticalChapter, SpacesAtTheEndOfABatchOpenNoColumn) {
  for (int length = 1; length < 9; length++) {
    SCOPED_TRACE(length);
    cacheName = std::to_string(length);
    std::string body = "<ul>";
    for (int item = 0; item < 60; item++) {
      body += "<li>";
      for (int i = 0; i < length; i++) body += "字";
      body += "\n    </li>";
    }
    build(body + "</ul>", "", 4000);
    const std::vector<VerticalGlyph>& glyphs = section->getPage(0)->glyphs;
    for (size_t i = 1; i < glyphs.size(); i++) EXPECT_LE(glyphs[i].column, glyphs[i - 1].column + 1) << i;
  }
}

TEST_F(VerticalChapter, AParagraphOfSpaceKeepsItsColumnAtTheEndOfABatch) {
  // Each end, and the blank columns after it.
  const std::pair<const char*, int> ends[] = {{"OK</p><p>&nbsp;</p>", 1}, {"</p><p>&nbsp;</p><p>&nbsp;</p>", 2}};
  for (const auto& [end, blank] : ends) {
    for (int length = 150; length < 175; length++) {
      if (length % 9 == 0) continue;  // the text ends at the foot
      SCOPED_TRACE(end + std::to_string(length));
      cacheName = std::to_string(blank * 1000 + length);
      std::string body = "<p>";
      for (int i = 0; i < length; i++) body += "字";
      build(body + end + "<p>二</p>", "p{text-indent:1em}", 4000);
      const std::vector<VerticalGlyph>& glyphs = section->getPage(0)->glyphs;
      ASSERT_GT(glyphs.size(), 2U);
      EXPECT_EQ(glyphs.back().column, glyphs[glyphs.size() - 2].column + blank + 1);
    }
  }
}

TEST_F(VerticalChapter, ABlockThatEndsAtTheFootOfAPageLeavesNoFrameOnTheNext) {
  int i = 0;
  for (const char* css : {".s{border:1px solid;margin-top:1em}", ".s{border:1px solid}"}) {
    // One of these lengths fills the page to its foot.
    for (int length = 1; length < 25; length++) {
      SCOPED_TRACE(std::string(css) + std::to_string(length));
      cacheName = std::to_string(i++);
      std::string body = "<div class=\"s\"><p>";
      for (int n = 0; n < length; n++) body += "字";
      build(body + "</p></div><p>後</p>", css, 60);
      const VerticalPage* last = section->getPage(section->pageCount - 1);
      if (last->boxes.empty()) {
        // The frame is closed on the page where the block ends.
        const uint8_t edges = section->getPage(section->pageCount - 2)->boxes.back().edges;
        EXPECT_FALSE(edges & VerticalBoxRect::EXTEND_LEFT);
        EXPECT_TRUE(edges & VerticalBoxRect::DRAW_LEFT);
        last = section->getPage(section->pageCount - 1);
      }
      for (const auto& box : last->boxes) {
        EXPECT_TRUE(std::any_of(last->glyphs.begin(), last->glyphs.end(), [&](const VerticalGlyph& g) {
          return g.codepoint != 0x5F8C && g.x >= box.x && g.x < box.x + box.w;
        }));
      }
    }
  }
}

// The layout gets a chapter in batches of about 160 characters, so the longer blocks also end at a batch's end.
TEST_F(VerticalChapter, ABlockThatFillsItsLastPageClosesItsFrameThere) {
  int i = 0;
  const std::vector<std::pair<const char*, std::vector<const char*>>> cases = {
      {".s{border:1px solid}", {"", "10", "abc", "!?", " Sokrates", "abc def ghi jkl"}},
      {".s{border:1px solid;margin-top:1em}", {"", "10", "abc", " Sokrates"}}};
  for (const auto& [css, ends] : cases) {
    for (const char* end : ends) {
      for (const char* after : {"", "<p>後</p>"}) {
        for (int length = 60; length < 260; length++) {
          SCOPED_TRACE(std::string(css) + end + after + std::to_string(length));
          cacheName = std::to_string(i++);
          std::string body = "<p>前</p><div class=\"s\"><p>";
          for (int n = 0; n < length; n++) body += "字";
          build(body + end + "</p></div>" + after, css);
          int last = -1;
          for (int p = 0; p < section->pageCount; p++) {
            const auto& boxes = section->getPage(p)->boxes;
            if (boxes.empty()) continue;
            if (last >= 0) EXPECT_TRUE(section->getPage(last)->boxes.back().edges & VerticalBoxRect::EXTEND_LEFT);
            last = p;
          }
          ASSERT_GE(last, 0);
          const auto& boxes = section->getPage(last)->boxes;
          EXPECT_TRUE(boxes.back().edges & VerticalBoxRect::DRAW_LEFT);
          EXPECT_FALSE(boxes.back().edges & VerticalBoxRect::EXTEND_LEFT);
          // The block's last text is on the page its frame closes on.
          int textEnd = -1;
          for (int p = 0; p < section->pageCount; p++) {
            for (const VerticalGlyph& g : section->getPage(p)->glyphs) {
              if (g.codepoint != U'前' && g.codepoint != U'後') textEnd = p;
            }
          }
          EXPECT_EQ(textEnd, last);
        }
      }
    }
  }
}

TEST_F(VerticalChapter, TextAfterAnImageInAParagraphIsNotIndented) {
  build("<p>一<img src=\"a.png\"/>二</p><p>三</p>", "p{text-indent:1em}", 40);
  EXPECT_EQ(columns(), (Columns{"1:一", "|", "|", "0:二", "|", "1:三"}));
}

TEST_F(VerticalChapter, ALineBreakAfterALatinWordHoldsAtTheEndOfABatch) {
  for (int length = 150; length < 180; length += 3) {
    SCOPED_TRACE(length);
    cacheName = std::to_string(length);
    std::string body = "<p>";
    for (int i = 0; i < length; i++) body += "字";
    build(body + "Hello<br/>world</p>", "p{text-indent:1em}");
    std::vector<std::string> runs;
    for (int i = 0; i < section->pageCount; i++) {
      const VerticalPage* page = section->getPage(i);
      for (const VerticalGlyph& g : page->glyphs) {
        if (g.renderKind == VerticalGlyph::RotatedRun) runs.emplace_back(page->glyphText(g));
      }
    }
    EXPECT_EQ(runs, (std::vector<std::string>{"Hello", "world"}));
  }
}

TEST_F(VerticalChapter, TextBeforeANestedBlockEndsItsColumn) {
  build("<ul><li>甲<ul><li>乙</li></ul></li></ul><div>前<p>中</p>後</div>");
  EXPECT_EQ(columns(), (Columns{"[0:•]1:甲", "[1:•]2:乙", "0:前", "0:中", "0:後"}));
}

TEST_F(VerticalChapter, PreformattedTextStartsItsOwnColumns) {
  build("前<pre>一\n二</pre>後");
  EXPECT_EQ(columns(), (Columns{"0:前", "0:一", "0:二", "0:後"}));
}

TEST_F(VerticalChapter, SourceLineEndsAreColumnsOnlyWhereWhiteSpaceIsKept) {
  build("<p>一行目\n二行目</p><p>one\n  two</p>", "", 2000);
  EXPECT_EQ(columns(), (Columns{"0:一行目二行目", "0:one two"}));
  cacheName = "kept";
  build(
      "<pre>一\n二</pre><p class=\"k\">三\n四</p><div class=\"k\"><p class=\"n\">五\n六</p></div>"
      "<p class=\"l\">七\n八</p>",
      ".k{white-space:pre-wrap}.n{white-space:normal}.l{white-space:pre-line}", 2000);
  EXPECT_EQ(columns(), (Columns{"0:一", "0:二", "0:三", "0:四", "0:五六", "0:七", "0:八"}));
  // pre-line keeps the line ends and collapses the spaces, also those at a line end.
  cacheName = "pre-line";
  build("<p class=\"l\">one   two  \n   three\n四</p>", ".l{white-space:pre-line}", 2000);
  EXPECT_EQ(columns(), (Columns{"0:one two", "0:three", "0:四"}));
}

// A chapter is laid out again when a value in its header differs, whichever one it is.
TEST_F(VerticalChapter, EachLayoutValueIsPartOfTheCacheKey) {
  ReaderRenderSpec spec;
  prepare("<p>前</p>", {}, VIEWPORT_W, UINT32_MAX, spec);
  spec.fontId = 0x01020304;
  spec.characterSpacing = -1;
  spec.rightMarginPx = 0x0506;
  spec.bookFontsSignature = 0x0708090A;
  const auto reopen = [&](const ReaderRenderSpec& now) {
    return VerticalSection(epub, 0, renderer).loadSectionFile(now, false);
  };
  using Change = void (*)(ReaderRenderSpec&);
  const Change changes[] = {
      [](ReaderRenderSpec& s) { s.fontId++; },
      [](ReaderRenderSpec& s) { s.viewportWidth++; },
      [](ReaderRenderSpec& s) { s.viewportHeight++; },
      [](ReaderRenderSpec& s) { s.lineSpacingLevel = 2; },
      [](ReaderRenderSpec& s) { s.embeddedStyle = false; },
      [](ReaderRenderSpec& s) { s.furiganaEnabled = false; },
      [](ReaderRenderSpec& s) { s.rubyScale = 153; },
      [](ReaderRenderSpec& s) { s.generatedRubyHidden = true; },
      [](ReaderRenderSpec& s) { s.characterSpacing = 1; },
      [](ReaderRenderSpec& s) { s.rightMarginPx++; },
      [](ReaderRenderSpec& s) { s.bookFontsSignature++; },
      [](ReaderRenderSpec& s) { s.companionFontId = 5; },
  };
  for (size_t i = 0; i < std::size(changes); i++) {
    ASSERT_TRUE(section->createSectionFile(spec));
    EXPECT_TRUE(reopen(spec)) << i;
    ReaderRenderSpec changed = spec;
    changes[i](changed);
    EXPECT_FALSE(reopen(changed)) << i;
  }

  // The header as older firmware wrote it: 400x200, normal line spacing, half-size furigana, one page.
  ASSERT_TRUE(section->createSectionFile(spec));
  HalFile in;
  ASSERT_TRUE(in.open((epub->getCachePath() + "/vsections/0.bin").c_str(), "rb"));
  uint8_t header[20];
  ASSERT_EQ(in.read(header, sizeof(header)), static_cast<int>(sizeof(header)));
  const uint8_t expected[] = {4, 3, 2, 1, 0x90, 1, 200, 0, 1, 64, 0xFF, 6, 5, 0x0A, 9, 8, 7, 1, 0};
  EXPECT_EQ(std::vector<uint8_t>(header + 1, header + 20), std::vector<uint8_t>(expected, expected + 19));
}

// Fails each read and each seek of an open in turn. The saved chapter may be fine, so it stays.
TEST_F(VerticalChapter, ACardErrorOnOpenKeepsTheSavedChapter) {
  ReaderRenderSpec spec;
  prepare("<p>前</p><p>後</p>", {}, VIEWPORT_W, UINT32_MAX, spec);
  ASSERT_TRUE(section->createSectionFile(spec));
  const std::string path = epub->getCachePath() + "/vsections/0.bin";
  // As after a build that ran short of memory: this open has no more than it had.
  {
    HalFile degraded;
    ASSERT_TRUE(degraded.open((path + ".deg").c_str(), "wb"));
    const uint32_t headroom = UINT32_MAX - 100 * 1024;
    degraded.write(&headroom, sizeof(headroom));
  }
  for (const bool retryDegraded : {false, true}) {
    ESP.maxAllocHeap = UINT32_MAX - 100 * 1024;
    for (int* const calls : {&HalFileTest::readsUntilFailure, &HalFileTest::seeksUntilFailure}) {
      // Once: a second try succeeds. From there on: no more than the second try.
      for (const bool keepFailing : {false, true}) {
        for (int n = 0;; n++) {
          ASSERT_LT(n, 200);
          VerticalSection opened(epub, 0, renderer);
          HalFileTest::keepFailing = keepFailing;
          *calls = n;
          Storage.readOpens = 0;
          const bool loaded = opened.loadSectionFile(spec, retryDegraded);
          const bool noError = HalFileTest::failures == 0;
          HalFileTest::reset();
          ASSERT_TRUE(std::filesystem::exists(path)) << n;
          EXPECT_LE(Storage.readOpens, retryDegraded ? 4 : 2) << n;
          EXPECT_EQ(loaded, noError || !keepFailing) << n;
          if (loaded) {
            EXPECT_EQ(opened.pageCount, section->pageCount) << n;
            EXPECT_EQ(opened.visibleChars, section->visibleChars) << n;
          }
          if (noError) break;
        }
      }
    }
    ESP.maxAllocHeap = UINT32_MAX;
  }
  // A missing file and one of other settings are not tried twice.
  Storage.readOpens = 0;
  ReaderRenderSpec other = spec;
  other.fontId++;
  EXPECT_FALSE(VerticalSection(epub, 0, renderer).loadSectionFile(other));
  EXPECT_EQ(Storage.readOpens, 1);
  EXPECT_FALSE(VerticalSection(epub, 0, renderer).loadSectionFile(spec));
  EXPECT_EQ(Storage.readOpens, 1);
  // A file that is really cut short is laid out again.
  for (const int bytes : {0, 1, 20, 31, 40}) {
    ASSERT_TRUE(section->createSectionFile(spec));
    std::filesystem::resize_file(path, bytes);
    EXPECT_FALSE(VerticalSection(epub, 0, renderer).loadSectionFile(spec)) << bytes;
    EXPECT_FALSE(std::filesystem::exists(path)) << bytes;
  }
}

TEST_F(VerticalChapter, JunkAfterTheEndTagIsIgnored) {
  ReaderRenderSpec spec;
  const auto buildWith = [&](const std::string& tail) {
    cacheName += "x";
    prepare("<p>前</p><p>後</p>", {}, VIEWPORT_W, UINT32_MAX, spec);
    epub->html += tail;
    return section->createSectionFile(spec);
  };
  for (const std::string tail : {"\n", "junk", "<p>more</p>", "</div>", "&nbsp;"}) {
    ASSERT_TRUE(buildWith(tail)) << tail;
    EXPECT_EQ(columns(), (Columns{"0:前", "0:後"})) << tail;
  }
  // Longer than the parse buffer, and in slices.
  ASSERT_TRUE(buildWith(std::string(20000, 'x')));
  EXPECT_EQ(columns(), (Columns{"0:前", "0:後"}));
  // Stopped at any callback and resumed, </html> included.
  for (uint32_t slice = 2; slice < 40; slice++) {
    cacheName = "slice" + std::to_string(slice);
    prepare("<p>前</p><p>後</p>", {}, VIEWPORT_W, UINT32_MAX, spec);
    epub->html += "junk";
    ASSERT_TRUE(section->startBuild(spec));
    hostMillisStep = 1;
    auto step = VerticalSection::BuildStep::InProgress;
    for (int i = 0; i < 1000 && step == VerticalSection::BuildStep::InProgress; i++)
      step = section->buildSomeMore(slice);
    hostMillisStep = 0;
    ASSERT_EQ(step, VerticalSection::BuildStep::Done) << slice;
    EXPECT_EQ(columns(), (Columns{"0:前", "0:後"})) << slice;
  }

  // An error before </html> still fails.
  cacheName += "bad";
  prepare("<p>前</div>", {}, VIEWPORT_W, UINT32_MAX, spec);
  EXPECT_FALSE(section->createSectionFile(spec));
}

// Each read takes the storage lock, so a page turn must not need one for each field of each character.
TEST_F(VerticalChapter, APageIsReadWithFewCardCalls) {
  std::string text;
  for (int i = 0; i < 400; i++) text += "あ";
  viewportHeight = 600;
  build("<p>" + text + "</p>");
  HalFileTest::reads = 0;
  const VerticalPage* page = section->getPage(0);
  ASSERT_NE(page, nullptr);
  ASSERT_EQ(page->glyphs.size(), 330u);
  EXPECT_LE(HalFileTest::reads, 330 / 6 + 10);
  RecordProperty("reads", HalFileTest::reads);
}

// The largest block a page read can use.
struct LowHeap {
  explicit LowHeap(const size_t bytes = 1024) { fake::largestBlock = bytes; }
  ~LowHeap() { fake::largestBlock = size_t{1} << 30; }
};

// With PSRAM the buffers of a page come from there, so little internal RAM does not stop a page read.
TEST_F(VerticalChapter, APageIsReadIntoPsram) {
  std::string text;
  for (int i = 0; i < 250; i++) text += "あ";
  build("<p><a href=\"x.xhtml\">先</a><ruby>漢字<rt>かんじ</rt></ruby>" + text + "</p><img src=\"a.png\"/>");
  ASSERT_GE(section->pageCount, 3);
  {
    const LowHeap lowHeap;
    EXPECT_EQ(section->getPage(0), nullptr);
    EXPECT_TRUE(section->lastReadHeapRefused());
  }
  // About 2 KB of glyphs: too little for malloc to ask PSRAM first, but it goes there when internal RAM is full.
  const LowHeap lowHeap;
  fake::psramBlock = size_t{1} << 20;
  const VerticalPage* page = section->getPage(0);
  fake::psramBlock = 0;
  ASSERT_NE(page, nullptr);
  EXPECT_GT(page->glyphs.size(), 50u);
  EXPECT_LT(page->glyphs.size() * sizeof(VerticalGlyph), HalMemory::PSRAM_FIRST_BYTES);
}

// A count that runs past the end of the cache is damage, so the reader rebuilds the chapter instead of
// waiting for more memory.
TEST_F(VerticalChapter, ADamagedPageIsNotLowMemory) {
  std::string text;
  for (int i = 0; i < 150; i++) text += "あ";
  build("<p>" + text + "</p>");
  ASSERT_EQ(section->pageCount, 2);
  const VerticalPage& first = *section->getPage(0);
  const auto glyphs = static_cast<uint32_t>(first.glyphs.size());
  uint8_t pattern[8];
  memcpy(pattern, &glyphs, 4);
  memcpy(pattern + 4, &first.columnCount, 2);
  memcpy(pattern + 6, &first.rowsPerColumn, 2);
  const std::string path = epub->getCachePath() + "/vsections/0.bin";
  std::string bytes;
  {
    HalFile in;
    ASSERT_TRUE(in.open(path.c_str(), "rb"));
    bytes.resize(in.size());
    ASSERT_EQ(in.read(reinterpret_cast<uint8_t*>(bytes.data()), bytes.size()), static_cast<int>(bytes.size()));
  }
  const size_t at = bytes.find(std::string(reinterpret_cast<const char*>(pattern), sizeof(pattern)));
  ASSERT_NE(at, std::string::npos);
  const auto rewrite = [&](const uint32_t count) {
    memcpy(bytes.data() + at, &count, 4);
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    out.write(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
  };

  const LowHeap lowHeap;
  ASSERT_NE(section->getPage(1), nullptr);
  rewrite(4096);
  EXPECT_EQ(section->getPage(0), nullptr);
  EXPECT_FALSE(section->lastReadHeapRefused());
}

// All that a page record holds, as text.
std::string pageDump(const VerticalPage& page) {
  std::string out = std::to_string(page.visibleTextOffset) + " " + std::to_string(page.columnCount) + " " +
                    std::to_string(page.rowsPerColumn);
  if (page.isImagePage()) {
    return out + " " + page.imagePath + " " + page.imageSrcPath + " " + std::to_string(page.imageWidth) + "x" +
           std::to_string(page.imageHeight);
  }
  for (const auto& box : page.boxes) {
    for (const int v : {int{box.x}, int{box.y}, int{box.w}, int{box.h}, int{box.edges}}) out += " " + std::to_string(v);
  }
  for (const auto& link : page.links) out += " " + link.entry.href;
  for (const auto& g : page.glyphs) {
    for (const uint32_t v : {uint32_t{g.codepoint}, uint32_t{g.x}, uint32_t{g.y}, uint32_t{g.column}, uint32_t{g.row},
                             uint32_t{g.style}, uint32_t{g.scale8}, uint32_t{g.textOffsetLow}}) {
      out += " " + std::to_string(v);
    }
    out += page.glyphText(g);
  }
  return out;
}

// The mark of a note reference is read back from the page record.
TEST_F(VerticalChapter, MarksReferencesToNotes) {
  build(
      "<p>前<a href=\"n.xhtml#a\">先</a>文<a epub:type=\"noteref\" href=\"n.xhtml#b\">一</a>文<sup>"
      "<a href=\"n.xhtml#c\">2</a></sup>文<a href=\"n.xhtml#d\"><sup>3</sup></a>文<a href=\"n.xhtml#e\">※４</a>文"
      "<a href=\"n.xhtml#f\">5</a></p><p><sup><a href=\"c.xhtml#g\">6</a></sup>注</p>",
      "");
  const auto& links = section->getPage(0)->links;
  ASSERT_EQ(links.size(), 7u);
  const bool expected[] = {false, true, true, true, true, false, false};
  for (size_t i = 0; i < links.size(); i++) EXPECT_EQ(links[i].note, expected[i]) << links[i].entry.href;
}

TEST_F(VerticalChapter, TheStartOfALineTellsAWayBackFromANote) {
  std::string ruby;
  for (int i = 0; i < 48; i++) ruby += "<ruby>漢<rt>か</rt></ruby>";
  build(
      "<p><a href=\"c.xhtml#a\">[1]</a>一<br/><a href=\"c.xhtml#b\">[2]</a>二</p><p>&uarr;　<a "
      "href=\"c.xhtml#e\">※5</a>、<a href=\"c.xhtml#f\">※6</a>　二<a href=\"n.xhtml#g\">※7</a></p><p>" +
          ruby + "<a class=\"n\" href=\"n.xhtml#c\">3</a>文<a href=\"n.xhtml#d\">[4] </a></p>",
      ".n{vertical-align:super}");
  std::string notes;
  for (int page = 0; page < section->pageCount; page++) {
    for (const auto& link : section->getPage(page)->links)
      notes += link.entry.number + std::string(link.note ? "n " : " ");
  }
  EXPECT_EQ(notes, "1 2 ※5 ※6 ※7n 3n 4n ");
}

// One card error in a page record must not pass as a page with other text.
TEST_F(VerticalChapter, ACardErrorInsideAPageIsNotAPage) {
  build(
      "<p class=\"b\">一<ruby>漢字<rt>かんじ</rt></ruby>word<a href=\"x.xhtml\">先</a></p>"
      "<img src=\"a.png\"/><p>後</p>",
      ".b{border:1px solid;font-weight:bold}", 40);
  ASSERT_GT(section->pageCount, 1);
  int images = 0;
  for (int i = 0; i < section->pageCount; i++) {
    const std::string whole = pageDump(*section->getPage(i));
    images += section->getPage(i)->isImagePage();
    int failed = 0;
    for (int reads = 0;; reads++) {
      ASSERT_LT(reads, 5000);
      section->getPage(i == 0 ? 1 : 0);  // so that page i is read again
      HalFileTest::readsUntilFailure = reads;
      const VerticalPage* page = section->getPage(i);
      const bool noError = HalFileTest::readsUntilFailure >= 0;
      HalFileTest::readsUntilFailure = -1;
      if (page) {
        EXPECT_EQ(pageDump(*page), whole) << "page " << i << ", read " << reads;
      } else {
        EXPECT_FALSE(section->lastReadHeapRefused());
        failed++;
      }
      if (noError) break;
    }
    EXPECT_GT(failed, 5) << "page " << i;
  }
  EXPECT_EQ(images, 1);
}

// A rule can name the element around the one it styles, and its nesting ends where the element does.
TEST_F(VerticalChapter, RulesForNestedElementsApply) {
  constexpr const char* CSS = ".note p{margin-top:2em} div>p{margin-top:1em}";
  build(
      "<p>前</p><section class=\"note\"><p>一</p><p hidden=\"\">隠</p><p>二</p></section><p>三</p><div><p>四</p></div>",
      CSS);
  EXPECT_EQ(columns(), (Columns{"0:前", "2:一", "2:二", "0:三", "1:四"}));
}

// With too little memory for the CSS rules the chapter keeps all of its text, and its file is marked to be built again.
TEST_F(VerticalChapter, LowMemoryLeavesOutTheStylesAndKeepsTheText) {
  ReaderRenderSpec spec;
  prepare("<p class=\"a\">一</p><p style=\"margin-top:2em\">二</p>", ".a{margin-top:3em}", VIEWPORT_W, UINT32_MAX,
          spec);
  ESP.maxAllocHeap = 3 * 1024;
  const bool built = section->createSectionFile(spec);
  ESP.maxAllocHeap = UINT32_MAX;
  ASSERT_TRUE(built);
  EXPECT_TRUE(styles->empty());
  EXPECT_EQ(columns(), (Columns{"0:一", "2:二"}));
  EXPECT_TRUE(std::filesystem::exists(epub->getCachePath() + "/vsections/0.bin.deg"));
}

// The pages to be replaced stay until the new ones are saved, and a layout that fails waits for more memory.
TEST_F(VerticalChapter, AFailedLayoutKeepsTheOldPages) {
  ReaderRenderSpec spec;
  prepare("<p>一</p><p>二</p>", {}, VIEWPORT_W, UINT32_MAX, spec);
  ASSERT_TRUE(section->createSectionFile(spec));
  constexpr uint32_t ROOM = 100 * 1024;
  constexpr uint32_t MARGIN = best_effort_mark::RETRY_MARGIN;
  const std::string path = epub->getCachePath() + "/vsections/0.bin";
  const std::string old = path + ".old";
  const auto open = [&](VerticalSection& chapter) { return chapter.loadSectionFile(spec, true); };
  const auto pagesAreBack = [&] {
    EXPECT_FALSE(std::filesystem::exists(old));
    EXPECT_TRUE(VerticalSection(epub, 0, renderer).loadSectionFile(spec));
  };

  enum class End { NotStarted, Interrupted, Preview, PowerLoss, StartFails, ReadFails };
  for (const End end :
       {End::NotStarted, End::Interrupted, End::Preview, End::PowerLoss, End::StartFails, End::ReadFails}) {
    SCOPED_TRACE(static_cast<int>(end));
    best_effort_mark::write("T", path, ROOM - MARGIN);
    ESP.maxAllocHeap = ROOM;
    if (end == End::PowerLoss) {
      std::filesystem::rename(path, old);
      std::ofstream(path) << "unfinished";
      ESP.maxAllocHeap = ROOM - 1;
      VerticalSection chapter(epub, 0, renderer);
      EXPECT_TRUE(open(chapter));
      pagesAreBack();
      continue;
    }
    {
      VerticalSection chapter(epub, 0, renderer);
      ASSERT_FALSE(open(chapter));
      ASSERT_TRUE(chapter.hasOldPages());
      if (end == End::Interrupted) {
        ASSERT_TRUE(chapter.startBuild(spec));
      } else if (end == End::Preview) {
        chapter.setAnchor(0, /*previewOnly=*/true, nullptr);
        ASSERT_TRUE(chapter.startBuild(spec));
        ASSERT_EQ(chapter.buildSomeMore(0), VerticalSection::BuildStep::Failed);
      } else if (end == End::StartFails) {
        HalFileTest::onlyFor = "0.bin";
        HalFileTest::failNextWriteOpen = true;
        ASSERT_FALSE(chapter.startBuild(spec));
      } else if (end == End::ReadFails) {
        ASSERT_TRUE(chapter.startBuild(spec));
        HalFileTest::keepFailing = true;
        HalFileTest::readsUntilFailure = 0;
        ASSERT_EQ(chapter.buildSomeMore(0), VerticalSection::BuildStep::Failed);
      }
      HalFileTest::reset();
    }
    pagesAreBack();
    const bool failed = end == End::StartFails || end == End::ReadFails;
    VerticalSection again(epub, 0, renderer);
    EXPECT_EQ(open(again), failed);
  }

  best_effort_mark::write("T", path, ROOM - MARGIN);
  VerticalSection chapter(epub, 0, renderer);
  ASSERT_FALSE(open(chapter));
  EXPECT_TRUE(chapter.createSectionFile(spec));
  EXPECT_FALSE(chapter.hasOldPages());
  EXPECT_FALSE(best_effort_mark::exists(path));
  ESP.maxAllocHeap = UINT32_MAX;
  pagesAreBack();
}

// Rules that leave too little heap for the rest of the layout are given up, also when they fit.
TEST_F(VerticalChapter, RulesMustLeaveRoomForTheLayout) {
  ReaderRenderSpec spec;
  prepare("<p class=\"a\">一</p>", ".a{margin-top:3em}", VIEWPORT_W, UINT32_MAX, spec);
  fake::largestBlock = 20 * 1024;
  const bool built = section->createSectionFile(spec);
  fake::largestBlock = size_t{1} << 30;
  ASSERT_TRUE(built);
  EXPECT_EQ(columns(), (Columns{"0:一"}));
  EXPECT_TRUE(std::filesystem::exists(epub->getCachePath() + "/vsections/0.bin.deg"));
}

// The reader keeps one rule table for the book: it is empty again after each build.
TEST_F(VerticalChapter, ABuildReleasesTheRules) {
  build("<p class=\"a\">一</p>", ".a{margin-top:1em}");
  EXPECT_EQ(columns(), (Columns{"1:一"}));
  EXPECT_TRUE(styles->empty());
}

TEST_F(VerticalChapter, AttributeNamesInCapitalsAreRead) {
  build(
      "<P>前</P><P ID=\"z\" CLASS=\"s\">後<A HREF=\"x.xhtml\">先</A></P><P STYLE=\"margin-top:2em\">下</P>"
      "<OL START=\"5\"><LI>五</LI><LI VALUE=\"9\">九</LI></OL>",
      ".s{margin-top:1em}", 200);
  EXPECT_EQ(columns(), (Columns{"0:前", "1:後先", "2:下", "[0:5]2:五", "[0:9]2:九"}));
  EXPECT_EQ(section->getPage(0)->links.size(), 1u);
  EXPECT_EQ(section->findAnchor("z"), std::optional<int>(0));
}

// Each character with the text offset that selection and highlights give it, on all pages.
std::vector<std::pair<char32_t, uint32_t>> cellOffsets(const GfxRenderer& renderer, const VerticalSection& section) {
  std::vector<std::pair<char32_t, uint32_t>> out;
  for (int i = 0; i < section.pageCount; i++) {
    const VerticalPage* page = section.getPage(i);
    struct Seen {
      const VerticalPage* page;
      std::vector<std::pair<char32_t, uint32_t>>* out;
    } seen{page, &out};
    forEachVerticalClipCell(
        renderer, *page, 0, 0, 0, &seen,
        [](void* ctx, const VerticalClipCell& cell) {
          const Seen& s = *static_cast<Seen*>(ctx);
          s.out->emplace_back(s.page->glyphs[cell.glyphIndex].codepoint, cell.startOffset);
          return true;
        },
        0);
  }
  return out;
}

// Highlights are saved as text offsets and drawn as these cells: beside a larger or smaller sideways word each
// character keeps its own offset and its own place.
TEST_F(VerticalChapter, CellsBesideASizedLatinWordDoNotOverlap) {
  viewportHeight = 600;  // one column, so the word is not split
  for (const char* size : {"0.5em", "0.75em", "1em", "1.5em", "2em"}) {
    cacheName = size;
    build("<p>一二<span class=\"z\">Large 123</span>三四五</p>", std::string(".z{font-size:") + size + "}");
    ASSERT_EQ(section->pageCount, 1);
    struct Seen {
      uint32_t offset = 0;
      int bottom = 0;
      const char* size;
    } seen{.size = size};
    forEachVerticalClipCell(
        renderer, *section->getPage(0), 0, 0, 0, &seen,
        [](void* ctx, const VerticalClipCell& cell) {
          Seen& s = *static_cast<Seen*>(ctx);
          EXPECT_EQ(cell.startOffset, s.offset) << s.size;
          // Only the white of the two glyphs, 2px each, may be shared.
          EXPECT_GE(cell.y, s.bottom - 4) << s.size << ", offset " << cell.startOffset;
          s.offset = cell.endOffset;
          s.bottom = cell.y + cell.height;
          return true;
        },
        0);
    EXPECT_EQ(seen.offset, 14u) << size;
  }
}

// A character's offset is its place in the chapter's text, counted as horizontal books count it: <br> adds
// nothing, an entity and the text of <rt> count. So it is the same on every page size and in both layouts.
TEST_F(VerticalChapter, TextOffsetsDoNotDependOnThePage) {
  const std::string body =
      "<p>一二<br/>三<ruby>漢<rt>かん</rt></ruby>四&mdash;五<br/><br/>六</p><p>七</p>"
      "<table><tr><th>八<br/></th><td>\n &nbsp;</td></tr><tr><td><b>九<br/></b></td><td><br/>十</td></tr></table>";
  // In the table, "\n &nbsp;" takes three places.
  const std::vector<std::pair<char32_t, uint32_t>> expected = {{U'一', 0},  {U'二', 1},  {U'三', 2},  {U'漢', 3},
                                                               {U'四', 6},  {U'—', 7},   {U'五', 8},  {U'六', 9},
                                                               {U'七', 10}, {U'八', 11}, {U'九', 15}, {U'十', 16}};
  // One page, a page for each character, and two characters on a page.
  for (const auto [width, height] : {std::pair{VIEWPORT_W, VIEWPORT_H}, {40, 20}, {40, 40}}) {
    SCOPED_TRACE(height);
    viewportHeight = height;
    cacheName = std::to_string(height);
    build(body, {}, width);
    EXPECT_EQ(cellOffsets(renderer, *section), expected);
  }
}

TEST_F(VerticalChapter, MarkersTakeNoTextPosition) {
  // The visible text, with its positions: a marker must not move any of them.
  const std::u32string text = U"前牛乳あいうえおかきくけこ本";
  build("<p>前</p><ol><li>牛乳</li><li><a href=\"x.xhtml\">あいうえおかきくけこ</a></li><li>本</li></ol>");
  struct Seen {
    const std::u32string& text;
    const VerticalPage* page = nullptr;
    size_t count = 0;
  } seen{text, section->getPage(0)};
  forEachVerticalClipCell(
      renderer, *seen.page, 0, 0, 0, &seen,
      [](void* ctx, const VerticalClipCell& cell) {
        Seen& s = *static_cast<Seen*>(ctx);
        EXPECT_EQ(cell.startOffset, s.count);
        EXPECT_EQ(s.page->glyphs[cell.glyphIndex].codepoint, s.text[s.count]);
        s.count++;
        return true;
      },
      0);
  EXPECT_EQ(seen.count, text.size());

  ASSERT_EQ(seen.page->links.size(), 1u);
  size_t linked = 0;
  for (const VerticalGlyph& g : seen.page->glyphs) {
    linked += g.linkId != 0;
    if (g.renderKind == VerticalGlyph::ListMarker) EXPECT_EQ(g.linkId, 0);
  }
  EXPECT_EQ(linked, 10u);
  EXPECT_EQ(PageTextExtractor::fromVerticalPage(*seen.page), "前\n牛乳\nあいうえおかきくけこ\n本");
  EXPECT_EQ(PageTextExtractor::fromVerticalPage(*seen.page, EpdFontFamily::REGULAR),
            "前1\n牛乳2\nあいうえおかきくけこ3\n本");
}

TEST_F(VerticalChapter, APageThatStartsWithAMarkerIsFoundByItsText) {
  std::string body = "<ol>";
  for (int i = 0; i < 25; i++) body += "<li>\n字</li>\n";
  build(body + "</ol>");
  ASSERT_GE(section->pageCount, 2);
  for (int i = 1; i < section->pageCount; i++) {
    const auto offset = section->getVisibleTextOffsetForPage(i);
    ASSERT_TRUE(offset);
    EXPECT_EQ(section->getPageForVisibleTextOffset(*offset), i);
    EXPECT_EQ(section->getPageForVisibleTextOffset(*offset - 1), i - 1);
    EXPECT_EQ(section->getPage(i)->glyphs.front().renderKind, VerticalGlyph::ListMarker);
  }
}

// Saved text is found where it is, or nearest to where an older counting put it.
TEST_F(VerticalChapter, SavedTextIsFoundNearItsOffset) {
  using verticalTextSearch::Found;
  std::string body = "<p>";
  for (int i = 0; i < 30; i++) body += "春夏秋冬<br/>";
  body += "山川 ab cd 草木<br/>月日</p><p>春夏秋冬</p>";
  // 120 characters before 山.
  for (const auto [width, height] : {std::pair{VIEWPORT_W, VIEWPORT_H}, {40, 40}}) {
    viewportHeight = height;
    cacheName = "search" + std::to_string(height);
    build(body, {}, width);
    verticalTextSearch::Range range;
    // At its offset; spaces are not compared.
    ASSERT_EQ(verticalTextSearch::find(*section, "山川ab  cd草木", 120, range), Found::Yes) << height;
    EXPECT_EQ(range.start, 120u);
    EXPECT_EQ(range.end, 131u);
    // An offset that also counted the 30 <br> before it.
    ASSERT_EQ(verticalTextSearch::find(*section, "山川 ab cd 草木", 150, range), Found::Yes);
    EXPECT_EQ(range.start, 120u);
    // The nearest of several places.
    ASSERT_EQ(verticalTextSearch::find(*section, "春夏秋冬", 112, range), Found::Yes);
    EXPECT_EQ(range.start, 112u);
    ASSERT_EQ(verticalTextSearch::find(*section, "春夏秋冬", 150, range), Found::Yes);
    EXPECT_EQ(range.start, 133u);
    EXPECT_EQ(range.end, 137u);
    // Two places as near, or none: no clear place.
    EXPECT_EQ(verticalTextSearch::find(*section, "春夏秋冬", 6, range), Found::No);
    EXPECT_EQ(verticalTextSearch::find(*section, "山川ab草木", 120, range), Found::No);
    EXPECT_EQ(verticalTextSearch::find(*section, "雪", 120, range), Found::No);
    EXPECT_EQ(verticalTextSearch::find(*section, "  ", 120, range), Found::No);
  }
}

// A gaiji's replacement is not the book's text: it takes no offset, and its cells hold none, so a highlight of
// the text after it does not cover it.
TEST_F(VerticalChapter, AGaijiTakesNoTextPosition) {
  build("<p>一<img class=\"gaiji\" src=\"g.png\" alt=\"甲乙\"/>二三</p>");
  const VerticalPage* page = section->getPage(0);
  ASSERT_NE(page, nullptr);
  VerticalCellOffsets offsets(*page);
  std::vector<std::tuple<char32_t, uint32_t, uint32_t>> cells;
  for (size_t i = 0; i < page->glyphs.size(); i++) {
    uint32_t start = 0;
    uint32_t codepoints = 0;
    if (offsets.next(i, start, codepoints)) cells.emplace_back(page->glyphs[i].codepoint, start, codepoints);
  }
  const std::vector<std::tuple<char32_t, uint32_t, uint32_t>> expected{
      {U'一', 0, 1}, {U'甲', 1, 0}, {U'乙', 1, 0}, {U'二', 1, 1}, {U'三', 2, 1}};
  EXPECT_EQ(cells, expected);
  verticalTextSearch::Range range;
  ASSERT_EQ(verticalTextSearch::find(*section, "一二", 0, range), verticalTextSearch::Found::Yes);
  EXPECT_EQ(range.end, 2u);
}

// The class can say more than gaiji, as in horizontal text: such a picture gets no page of its own.
TEST_F(VerticalChapter, AGaijiCanHaveALongerClassName) {
  build("<p>一<img class=\"gaiji-line\" src=\"g.png\" alt=\"甲\"/>二</p>");
  EXPECT_EQ(section->pageCount, 1);
  EXPECT_EQ(columns(), (Columns{"0:一甲二"}));
}

// A gaiji that ends a page holds no text either: it does not take the next page's first character.
TEST_F(VerticalChapter, AGaijiAtTheEndOfAPageTakesNoTextPosition) {
  std::string full = "<p>";
  for (int i = 0; i < 400; i++) full += "一";
  build(full + "</p>");
  const size_t perPage = section->getPage(0)->glyphs.size();
  ASSERT_GT(perPage, 1u);
  std::string body = "<p>";
  for (size_t i = 1; i < perPage; i++) body += "一";
  cacheName = "gaiji";
  build(body + "<img class=\"gaiji\" src=\"g.png\" alt=\"甲\"/>二三</p>");
  const auto end = static_cast<uint32_t>(perPage - 1);
  ASSERT_EQ(section->getVisibleTextOffsetForPage(1), end);
  const VerticalPage* page = section->getPage(0);
  ASSERT_NE(page, nullptr);
  ASSERT_EQ(page->glyphs.back().codepoint, U'甲');
  VerticalCellOffsets offsets(*page);
  uint32_t start = 0;
  uint32_t codepoints = 0;
  for (size_t i = 0; i < page->glyphs.size(); i++) offsets.next(i, start, codepoints);
  EXPECT_EQ(start, end);
  EXPECT_EQ(codepoints, 0u);
}

// A Latin phrase split over two columns or pages: each part has the offset of its own first letter, and a space
// before the phrase is not its first letter.
TEST_F(VerticalChapter, APartOfASplitPhraseHasItsOwnTextPosition) {
  using verticalTextSearch::Found;
  // Two columns on a page, and a page for each column.
  for (const uint16_t width : {60, 20}) {
    SCOPED_TRACE(width);
    cacheName = std::to_string(width);
    build("<p>あいうえお one two three four five。かき</p>", {}, width);
    const std::u32string source = U"あいうえお one two three four five。かき";
    int runs = 0;
    for (int p = 0; p < section->pageCount; p++) {
      const VerticalPage* page = section->getPage(p);
      ASSERT_NE(page, nullptr);
      if (p > 0 && page->glyphs.front().codepoint == 0) {
        EXPECT_EQ(page->visibleTextOffset, page->glyphs.front().textOffsetLow);
      }
      VerticalCellOffsets offsets(*page);
      for (size_t i = 0; i < page->glyphs.size(); i++) {
        uint32_t start = 0;
        uint32_t codepoints = 0;
        ASSERT_TRUE(offsets.next(i, start, codepoints));
        if (page->glyphs[i].codepoint != 0) continue;
        runs++;
        const std::string run = page->glyphText(page->glyphs[i]);
        std::string expected;
        for (uint32_t c = 0; c < codepoints; c++) utf8AppendCodepoint(source[start + c], expected);
        EXPECT_EQ(run, expected);
      }
    }
    EXPECT_GE(runs, 3);

    // A highlight that older firmware saved for a later part had the offset of the phrase, or an end too early.
    verticalTextSearch::Range range{5, 14};
    ASSERT_EQ(verticalTextSearch::correctRange(*section, "four five", false, range), Found::Yes);
    EXPECT_EQ(range.start, 20u);
    EXPECT_EQ(range.end, 29u);
    range = {6, 9};
    ASSERT_EQ(verticalTextSearch::correctRange(*section, "one two three", false, range), Found::Yes);
    EXPECT_EQ(range.start, 6u);
    EXPECT_EQ(range.end, 19u);
    // The saved text of a long highlight is cut short: its end stays.
    range = {0, 40};
    ASSERT_EQ(verticalTextSearch::correctRange(*section, "あいう", false, range), Found::Yes);
    EXPECT_EQ(range.end, 40u);
    // So does it when the start moves: forward to a later part, or back from an offset that also counted a <br>.
    range = {6, 34};
    ASSERT_EQ(verticalTextSearch::correctRange(*section, "four", true, range), Found::Yes);
    EXPECT_EQ(range.start, 20u);
    EXPECT_EQ(range.end, 34u);
    range = {22, 34};
    ASSERT_EQ(verticalTextSearch::correctRange(*section, "four", true, range), Found::Yes);
    EXPECT_EQ(range.start, 20u);
    EXPECT_EQ(range.end, 32u);
  }
}

// The same text as far on the other side is just as likely, even past the places compared first.
TEST_F(VerticalChapter, AFarTieIsNoClearPlace) {
  const std::string start = "一二三四五六七八九十百千";  // the 12 codepoints compared first
  const std::string wanted = start + "甲";
  std::string body = "<p>" + wanted;
  for (int i = 0; i < 5; i++) body += start + "乙";
  build(body + wanted + "</p>");
  verticalTextSearch::Range range;
  // Places 0 and 78, as far from 39 as each other, past five nearer places that start the same.
  EXPECT_EQ(verticalTextSearch::find(*section, wanted, 39, range), verticalTextSearch::Found::No);
  ASSERT_EQ(verticalTextSearch::find(*section, wanted, 38, range), verticalTextSearch::Found::Yes);
  EXPECT_EQ(range.start, 0u);
}

// Ends a build slice after one parse buffer.
static bool stopNextPoll = false;
static bool everyOtherPoll() {
  stopNextPoll = !stopNextPoll;
  return stopNextPoll;
}

// A page read while it was the last one built learns where the next page starts once that is built.
TEST_F(VerticalChapter, APageReadDuringTheBuildLearnsTheNextPageStart) {
  std::string body;
  for (int i = 0; i < 2000; i++) body += "<p>一二三四五六七八九十</p>";
  ReaderRenderSpec spec;
  prepare(body, {}, VIEWPORT_W, UINT32_MAX, spec);
  ASSERT_TRUE(section->startBuild(spec));
  stopNextPoll = false;
  const auto slice = [this] { return section->buildSomeMore(1000, &everyOtherPoll); };
  while (section->pageCount == 0) ASSERT_EQ(slice(), VerticalSection::BuildStep::InProgress);
  const int last = section->pageCount - 1;
  const VerticalPage* page = section->getPage(last);
  ASSERT_NE(page, nullptr);
  EXPECT_EQ(page->nextPageTextOffset, UINT32_MAX);

  // Still building: read back through the build's own file.
  while (section->pageCount <= last + 1) ASSERT_EQ(slice(), VerticalSection::BuildStep::InProgress);
  const auto nextStart = section->getVisibleTextOffsetForPage(last + 1);
  ASSERT_TRUE(nextStart.has_value());
  page = section->getPage(last);
  ASSERT_NE(page, nullptr);
  EXPECT_EQ(page->nextPageTextOffset, *nextStart);

  VerticalSection::BuildStep step;
  while ((step = section->buildSomeMore(0)) == VerticalSection::BuildStep::InProgress) {
  }
  ASSERT_EQ(step, VerticalSection::BuildStep::Done);
  EXPECT_EQ(section->getPage(last)->nextPageTextOffset, *nextStart);
}

// Text farther than SEARCH_CODEPOINTS from its offset is not looked for.
TEST_F(VerticalChapter, SavedTextIsLookedForNearItsOffsetOnly) {
  std::string body = "<p>雪";
  for (int i = 0; i < 2100; i++) body += "字";
  build(body + "</p>");
  verticalTextSearch::Range range;
  EXPECT_EQ(verticalTextSearch::find(*section, "雪字", 2040, range), verticalTextSearch::Found::Yes);
  EXPECT_EQ(verticalTextSearch::find(*section, "雪字", 2060, range), verticalTextSearch::Found::No);
}

// The horizontal layout leaves out what is hidden, its entities too.
TEST_F(VerticalChapter, AnEntityInAHiddenElementIsNotShown) {
  build("<p>一<span hidden=\"hidden\">&mdash;&amp;</span>二<span hidden=\"hidden\">&nbsp;</span>三</p>");
  std::u32string shown;
  for (const VerticalGlyph& g : section->getPage(0)->glyphs) shown += static_cast<char32_t>(g.codepoint);
  EXPECT_EQ(shown, U"一二三");
}

// Any entity the horizontal layout knows is shown, not only the common few.
TEST_F(VerticalChapter, EveryKnownEntityIsShown) {
  build("<p>一&hearts;&times;二</p>");
  std::u32string shown;
  for (const VerticalGlyph& g : section->getPage(0)->glyphs) shown += static_cast<char32_t>(g.codepoint);
  EXPECT_EQ(shown, U"一♥×二");
}

// The end of an inline element is no paragraph start: the space after it stays, as in horizontal text.
TEST_F(VerticalChapter, TheSpaceAfterAnInlineElementStays) {
  const std::string css = ".big{font-size:1em} .serif{font-family:serif}";
  int i = 0;
  for (const char* body :
       {"<p><b>word</b> next</p>", "<p><i>word</i> next</p>", "<p><span class=\"em-sesame\">word</span> next</p>",
        "<p><span class=\"big\">word</span> next</p>", "<p>word <b>next</b></p>", "<p><b>word </b>next</p>"}) {
    SCOPED_TRACE(body);
    cacheName = std::to_string(i++);
    build(body, css, 2000);
    std::string text;
    for (const std::string& column : columns()) text += column;
    EXPECT_EQ(text, "0:word next");
  }
  // After Japanese text a source line end joins nothing.
  cacheName = "jp";
  build("<p><b>文</b>\n章</p>", "", 2000);
  EXPECT_EQ(columns(), (Columns{"0:文章"}));
  // White space after an inline element at the end of a paragraph adds nothing.
  for (const char* end : {"文", "word"}) {
    cacheName = std::string("plain") + end;
    build(std::string("<p>") + end + "</p><p>次</p>", "", 2000);
    const Columns plain = columns();
    cacheName = std::string("bold") + end;
    build(std::string("<p><b>") + end + "</b>\n  </p>\n<p>次</p>", "", 2000);
    EXPECT_EQ(columns(), plain) << end;
  }
}

// font-weight from a class or a style="" is bold as <b> is, as in horizontal text.
TEST_F(VerticalChapter, FontWeightFromTheBookIsBold) {
  const auto boldOf = [this](const char32_t cp) {
    for (const VerticalGlyph& g : section->getPage(0)->glyphs) {
      if (g.codepoint == static_cast<uint32_t>(cp)) return (g.style & 1) != 0;
    }
    ADD_FAILURE() << "no glyph";
    return false;
  };
  build("<p>一<span class=\"w\">二</span>三<span style=\"font-weight:700\">四</span>五<b>六</b></p>",
        ".w{font-weight:bold}");
  EXPECT_FALSE(boldOf(U'一'));
  EXPECT_TRUE(boldOf(U'二'));
  EXPECT_FALSE(boldOf(U'三'));
  EXPECT_TRUE(boldOf(U'四'));
  EXPECT_FALSE(boldOf(U'五'));
  EXPECT_TRUE(boldOf(U'六'));
  cacheName = "block";
  build("<p class=\"w\">一</p><p>二</p>", "p.w{font-weight:700}");
  EXPECT_TRUE(boldOf(U'一'));
  EXPECT_FALSE(boldOf(U'二'));
}

// font-weight: normal clears bold as in horizontal text: a later rule for the same selector, a more
// specific rule, a style attribute, or an inner element. <b> stays bold.
TEST_F(VerticalChapter, FontWeightNormalClearsBold) {
  const auto boldOf = [this](const char32_t cp) {
    for (const VerticalGlyph& g : section->getPage(0)->glyphs) {
      if (g.codepoint == static_cast<uint32_t>(cp)) return (g.style & 1) != 0;
    }
    ADD_FAILURE() << "no glyph";
    return false;
  };
  build(
      "<p>一<span class=\"w\">二</span><span class=\"b n\">三</span><span class=\"b\" "
      "style=\"font-weight:normal\">四</span><span class=\"b\">五<span "
      "class=\"n\">六</span>七</span><b><span class=\"n\">八</span></b><span class=\"b\">九</span></p>",
      ".w{font-weight:bold} .w{font-weight:normal} span.n{font-weight:normal} .n{font-weight:bold} "
      ".b{font-weight:bold}");
  EXPECT_FALSE(boldOf(U'一'));
  EXPECT_FALSE(boldOf(U'二'));  // a later rule for the same selector
  EXPECT_FALSE(boldOf(U'三'));  // span.n is more specific than .b and .n
  EXPECT_FALSE(boldOf(U'四'));  // style=""
  EXPECT_TRUE(boldOf(U'五'));
  EXPECT_FALSE(boldOf(U'六'));  // an inner element
  EXPECT_TRUE(boldOf(U'七'));
  EXPECT_TRUE(boldOf(U'八'));  // inside <b>
  EXPECT_TRUE(boldOf(U'九'));
}

// Of the rules for an element the most specific wins, wherever it is in the stylesheet, as in horizontal text.
TEST_F(VerticalChapter, TheMostSpecificRuleWins) {
  build("<p class=\"a\">一</p><p class=\"b\">二</p><p>三</p>",
        "p.a{margin-top:3em} .a{margin-top:2em} .b{margin-top:2em} p{margin-top:1em}");
  EXPECT_EQ(columns(), (Columns{"3:一", "2:二", "1:三"}));
}

// A rule for vertical text alone wins over another of its specificity, wherever it is.
TEST_F(VerticalChapter, ARuleForVerticalTextWinsATie) {
  build("<p class=\"a\">一</p><p class=\"b\">二</p>",
        ".vrtl .a{margin-top:3em} .a{margin-top:1em} .vrtl .b{margin-top:3em} p.b{margin-top:2em}");
  EXPECT_EQ(columns(), (Columns{"3:一", "2:二"}));
}

// text-align: left, start or justify takes an element out of a centring rule: it starts at the head of the column.
TEST_F(VerticalChapter, TextAlignLeftClearsCentring) {
  build("<p>一</p><p class=\"l\">二</p><p class=\"j\">三</p><p style=\"text-align:start\">四</p>",
        "p{text-align:center} .l{text-align:left} .j{text-align:justify}");
  const Columns got = columns();
  ASSERT_EQ(got.size(), 4u);
  EXPECT_NE(section->getPage(0)->glyphs[0].y, 0);
  for (int i = 1; i < 4; i++) EXPECT_EQ(section->getPage(0)->glyphs[i].y, 0) << got[i];
}

// text-align: left on the first element in a centred block, and on each one after such an element.
TEST_F(VerticalChapter, TextAlignLeftClearsTheCentringOfTheBlockAroundIt) {
  build("<div class=\"c\"><p class=\"l\">一</p><p class=\"l\">二</p><p>三</p></div><p>四</p>",
        ".c{text-align:center} .l{text-align:left}");
  const VerticalPage* page = section->getPage(0);
  ASSERT_EQ(page->glyphs.size(), 4u);
  EXPECT_EQ(page->glyphs[0].y, 0);
  EXPECT_EQ(page->glyphs[1].y, 0);
  EXPECT_GT(page->glyphs[2].y, 0);
  EXPECT_EQ(page->glyphs[3].y, 0);
  for (int i = 0; i < 4; i++) EXPECT_EQ(page->glyphs[i].column, i);
}

// A frame stays in one piece.
TEST_F(VerticalChapter, TextAlignLeftInAFrameKeepsTheFrame) {
  build("<div class=\"c\"><p class=\"l\">一</p><p class=\"l\">二</p></div>",
        ".c{text-align:center;border:1px solid} .l{text-align:left}");
  EXPECT_EQ(section->getPage(0)->boxes.size(), 1u);
}

// A margin of 0 takes away the margin of a weaker rule. So does one in a unit the vertical layout does not use.
TEST_F(VerticalChapter, AMarginOfZeroClearsAWeakerOne) {
  build("<p>一</p><p class=\"n\">二</p><p class=\"x\">三</p><p style=\"margin:0\">四</p>",
        "p{margin-top:3em;margin-right:1em} .n{margin-top:0;margin-right:0} .x{margin:4px}");
  EXPECT_EQ(columns(), (Columns{"3:一", "0:二", "0:三", "0:四"}));
  const VerticalPage* page = section->getPage(0);
  for (int i = 1; i < 4; i++) EXPECT_EQ(page->glyphs[i].column, i);  // no blank column before them
}

TEST_F(VerticalChapter, BorderNoneClearsTheFrame) {
  build("<p>一</p><p class=\"n\">二</p><p style=\"border:0\">三</p>", "p{border:1px solid} .n{border:none}");
  EXPECT_EQ(section->getPage(0)->boxes.size(), 1u);
}

// The reader's font size is the size of the body, so the book's own size for it changes nothing.
TEST_F(VerticalChapter, TheFontSizeOfTheBodyIsIgnored) {
  bodyAttributes = " class=\"s\"";
  build("<p>一<span class=\"s\">二</span></p>", "html{font-size:3em} body{font-size:0.5em} .s{font-size:0.5em}");
  const std::vector<VerticalGlyph>& glyphs = section->getPage(0)->glyphs;
  ASSERT_EQ(glyphs.size(), 2u);
  EXPECT_EQ(glyphs[0].scale8, 8);
  EXPECT_EQ(glyphs[1].scale8, 4);
}

// An element with display: none is not laid out, as in horizontal text. The most specific rule decides.
TEST_F(VerticalChapter, ElementsTheBookHidesAreLeftOut) {
  build(
      "<p>一<span class=\"x\">隠</span>二</p><p class=\"x\">隠<b>隠</b><img src=\"a.png\"/>&nbsp;</p>"
      "<ol><li>三</li><li class=\"x\">隠</li><li>四</li></ol><table><tr><td class=\"x\">隠</td><td>五</td></tr></table>"
      "<p class=\"x y\">六</p><p style=\"display:none\">隠</p><p class=\"x\" style=\"display:block\">七</p>",
      "p.y{display:block} .x{display:none}");
  EXPECT_EQ(columns(), (Columns{"0:一二", "[0:1]2:三", "[0:2]2:四", "0:五", "0:六", "0:七"}));
}

// The base before a hidden reading is a base of its own: the next reading does not cover it.
TEST_F(VerticalChapter, AHiddenReadingAnnotatesNothing) {
  build("<p><ruby>山<rt class=\"x\">やま</rt>川<rt>かわ</rt></ruby><ruby>月<rt class=\"x\">つき</rt></ruby></p>",
        ".x{display:none}");
  const VerticalPage* page = section->getPage(0);
  ASSERT_EQ(page->glyphs.size(), 3u);
  EXPECT_EQ(page->glyphTextStr(page->glyphs[0]), "");
  EXPECT_EQ(page->glyphTextStr(page->glyphs[1]), "かわ");
  EXPECT_EQ(page->glyphTextStr(page->glyphs[2]), "");
}

// A link to a hidden heading leads to the text after it.
TEST_F(VerticalChapter, ALinkToAHiddenElementLeadsToTheTextAfterIt) {
  std::string body;
  // For some of these the text after it opens a page.
  for (int i = 0; i < 25; i++) {
    SCOPED_TRACE(i);
    body += "<p>前</p>";
    cacheName = std::to_string(i);
    build(body + "<p id=\"z\"/><div class=\"x\" id=\"a\"><h2 id=\"b\">隠</h2></div><p id=\"c\">後</p>",
          ".x{display:none}");
    ASSERT_EQ(section->getPage(section->pageCount - 1)->glyphs.back().codepoint, U'後');
    for (const char* id : {"z", "a", "b", "c"}) EXPECT_EQ(section->findAnchor(id), section->pageCount - 1) << id;
  }
}

// Every character of the chapter with its text offset, as "offset:character".
std::vector<std::string> placedText(const VerticalSection& section) {
  std::vector<std::string> out;
  for (int p = 0; p < section.pageCount; p++) {
    const VerticalPage& page = *section.getPage(p);
    VerticalCellOffsets offsets(page);
    for (size_t i = 0; i < page.glyphs.size(); i++) {
      uint32_t start = 0;
      uint32_t codepoints = 0;
      if (!offsets.next(i, start, codepoints)) continue;
      if (i == 0) EXPECT_EQ(start, page.visibleTextOffset);
      std::string text;
      if (page.glyphs[i].codepoint != 0) {
        utf8AppendCodepoint(page.glyphs[i].codepoint, text);
      } else {
        text = page.glyphText(page.glyphs[i]);
      }
      out.push_back(std::to_string(start) + ":" + text);
    }
  }
  return out;
}

// Hidden text is not counted, and the text around it is joined.
TEST_F(VerticalChapter, HiddenTextIsNotCounted) {
  build(
      "<p>一<span class=\"x\">隠<b>れた</b>&amp;<rp>外</rp><i hidden=\"\">外</i></span>二</p>"
      "<p>ab<i class=\"x\">隠</i>cd 12<i class=\"x\">隠</i>34</p><p class=\"x\">隠<ruby>漢<rt>かん</rt></ruby></p>"
      "<p>三</p><p class=\"x\">隠す</p>",
      ".x{display:none}");
  EXPECT_EQ(placedText(*section), (Columns{"0:一", "1:二", "2:abcd 1234", "11:三"}));
  EXPECT_EQ(section->visibleChars, 12u);
  EXPECT_EQ(section->readableChars, 11u);
}

// Hidden text inside a ruby base leaves the base and its reading as they are without it.
TEST_F(VerticalChapter, HiddenTextInARubyBaseChangesNothing) {
  build("<p>一<ruby>漢<span class=\"x\">隠す</span>字<b class=\"x\">隠</b>語<rt>かんじご</rt></ruby>二</p>",
        ".x{display:none}");
  const Columns hidden = placedText(*section);
  const std::string reading = section->getPage(0)->glyphTextStr(section->getPage(0)->glyphs[1]);
  cacheName = "plain";
  build("<p>一<ruby>漢字語<rt>かんじご</rt></ruby>二</p>");
  EXPECT_EQ(hidden, placedText(*section));
  EXPECT_EQ(reading, section->getPage(0)->glyphTextStr(section->getPage(0)->glyphs[1]));
  EXPECT_NE(reading, "");
}

// A marker longer than a column goes on at the head of the next one, and the text after it.
TEST_F(VerticalChapter, AMarkerLongerThanTheColumnWraps) {
  viewportHeight = 100;  // 5 cells
  build("<ol style=\"list-style-type:japanese-informal\" start=\"9999\"><li>本文です</li></ol><p>後</p>");
  EXPECT_EQ(columns(), (Columns{"[0:九][1:千][2:九][3:百][4:九]", "[0:十][1:九]3:本文", "2:です", "0:後"}));
  for (int i = 0; i < section->pageCount; i++) {
    for (const VerticalGlyph& g : section->getPage(i)->glyphs) EXPECT_LT(g.row, 5);
  }
}

// The markers and texts of every page follow each other down the column. The number of markers.
int expectNoOverlap(const VerticalSection& section, const int height) {
  int markers = 0;
  for (int p = 0; p < section.pageCount; p++) {
    const VerticalPage& page = *section.getPage(p);
    for (size_t i = 0; i < page.glyphs.size(); i++) {
      const VerticalGlyph& g = page.glyphs[i];
      markers += g.renderKind == VerticalGlyph::ListMarker;
      EXPECT_LE(g.y + glyphCellPx(g, 20), height);
      if (i == 0 || page.glyphs[i - 1].column != g.column) continue;
      const VerticalGlyph& above = page.glyphs[i - 1];
      EXPECT_GE(g.y, above.y + glyphCellPx(above, 20)) << "glyph " << i;
    }
  }
  return markers;
}

// A list in a table cell goes on below the text of the cell before it, also when that text has another size.
TEST_F(VerticalChapter, AListMarkerStaysBelowLargerText) {
  viewportHeight = 400;
  const std::pair<const char*, int> lists[] = {
      {"<ul><li>梨</li></ul>", 1},
      {"<ol><li>梨<ol><li>桃</li></ol></li></ol>", 2},
      {"<ul><li><ol style=\"list-style-type:japanese-informal\" start=\"11\"><li>桃</li></ol></li></ul>", 3}};
  int books = 0;
  for (const char* size : {"0.5em", "1em", "1.5em", "2em", "3em"}) {
    for (const auto& [list, markers] : lists) {
      std::string text;
      for (int count = 1; count <= 6; count++) {
        SCOPED_TRACE(std::string(size) + " x" + std::to_string(count) + " " + list);
        cacheName = std::to_string(books++);
        text += "大";
        build("<table><tr><td><span class=\"z\">" + text + "</span></td><td>" + list + "</td></tr></table>",
              std::string(".z{font-size:") + size + "}");
        EXPECT_EQ(expectNoOverlap(*section, viewportHeight), markers);
      }
    }
  }
}
