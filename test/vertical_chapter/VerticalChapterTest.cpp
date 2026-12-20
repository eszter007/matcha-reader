// Vertical chapters through the whole build: HTML and CSS in, the saved pages read back.
#include <Epub.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/VerticalSection.h>
#include <Epub/blocks/ImageBlock.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "activities/reader/VerticalClipCells.h"
#include "test/ScopedTempDir.h"

// The images of these chapters are smaller than the page.
void ImageBlock::fitWithin(int, int, int&, int&) {}

namespace {

// 10 columns of 10 cells.
constexpr uint16_t VIEWPORT_W = 400;
constexpr uint16_t VIEWPORT_H = 200;

class VerticalChapter : public testing::Test {
 protected:
  void build(const std::string& body, const std::string& css = {}, const uint16_t width = VIEWPORT_W) {
    epub = std::make_shared<Epub>();
    epub->cachePath = dir.path().string();
    epub->html = "<html><head><title>t</title></head><body>" + body + "</body></html>";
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
    ReaderRenderSpec spec;
    spec.viewportWidth = width;
    spec.viewportHeight = VIEWPORT_H;
    section = std::make_unique<VerticalSection>(epub, 0, renderer);
    ASSERT_TRUE(section->createSectionFile(spec));
  }

  // Each column as "row:text". Pages end with "|".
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
  GfxRenderer renderer;
  std::shared_ptr<Epub> epub;
  std::unique_ptr<CssParser> styles;
  std::unique_ptr<VerticalSection> section;
};

using Columns = std::vector<std::string>;

}  // namespace

TEST_F(VerticalChapter, ALineBreakBeforeAnIndentedParagraphLeavesNoEmptyColumn) {
  build("<h1>題</h1><div><p>一</p><br/><p>二</p></div>", "p{text-indent:1em}");
  EXPECT_EQ(columns(), (Columns{"0:題", "1:一", "1:二"}));
  EXPECT_EQ(section->getPage(0)->glyphs.back().column, 2);
}

TEST_F(VerticalChapter, TextBeforeANestedBlockEndsItsColumn) {
  build("<ul><li>甲<ul><li>乙</li></ul></li></ul><div>前<p>中</p>後</div>");
  EXPECT_EQ(columns(), (Columns{"0:甲", "0:乙", "0:前", "0:中", "0:後"}));
}

TEST_F(VerticalChapter, PreformattedTextStartsItsOwnColumns) {
  build("前<pre>一\n二</pre>後");
  EXPECT_EQ(columns(), (Columns{"0:前", "0:一", "0:二", "0:後"}));
}
