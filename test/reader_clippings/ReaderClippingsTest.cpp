#include <Arduino.h>
#include <BoardConfig.h>
#include <Epub/Page.h>
#include <Epub/VerticalParsedText.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "ClippingStore.h"
#include "ReaderClippings.h"
#include "activities/ActivityResult.h"
#include "clippings/ClippingsManager.h"

// Page.cpp also draws images; these tests have none.
void ImageBlock::render(GfxRenderer&, int, int) {}
void ImageBlock::renderPlaceholder(GfxRenderer&, int, int) const {}
bool ImageBlock::needsDecode() const { return false; }
bool ImageBlock::serialize(HalFile&) { return false; }
std::unique_ptr<ImageBlock> ImageBlock::deserialize(HalFile&, bool*) { return nullptr; }

namespace {
bool exportSucceeds = true;
int exportedPage = -1;
}  // namespace

bool ClippingsManager::saveClipping(const std::string&, const std::string&, const std::string&, const int pageNumber,
                                    const std::string&) {
  exportedPage = pageNumber;
  return exportSucceeds;
}

namespace {

using Fill = GfxRenderer::Fill;

constexpr uint16_t SPINE = 2;
constexpr ClippingPage PAGE{SPINE, 4, 10, 77, /*fontId=*/1, /*marginTop=*/20, /*marginLeft=*/10};

class ReaderClippingsTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    BoardConfig::eegoA4 = false;
    exportSucceeds = true;
    exportedPage = -1;
    fakeMillis = 1000;
    CLIPPINGS.unload();
    ASSERT_TRUE(CLIPPINGS.loadForBook("/book.epub", "Book", "Author", "epub"));
  }
  void TearDown() override { CLIPPINGS.unload(); }

  // A clipping of the chapter text [start, end).
  void clip(const uint32_t start, const uint32_t end, const uint16_t spine = SPINE) {
    ClippingResult selection;
    selection.text = "text";
    selection.startOffset = start;
    selection.endOffset = end;
    clippings.save({spine, PAGE.page, PAGE.pageCount, PAGE.layoutSignature, "Book", "Author", "Chapter"}, selection, 0);
  }

  GfxRenderer renderer;
  ReaderClippings clippings{renderer};
};

// One line at (5, 100): "one" at x 0, "two" at 30, "six" at 60, each 24 px wide.
Page horizontalPage() {
  std::vector<TextBlock::SourceRange> ranges(3);
  for (uint32_t i = 0; i < 3; i++) {
    ranges[i].start = i * 4;
    ranges[i].end = i * 4 + 3;
  }
  const std::vector<EpdFontFamily::Style> styles(3, EpdFontFamily::REGULAR);
  auto block = std::make_unique<TextBlock>(std::vector<std::string>{"one", "two", "six"},
                                           std::vector<int16_t>{0, 30, 60}, styles, std::vector<uint8_t>{},
                                           std::vector<uint16_t>{}, BlockStyle(), std::vector<std::string>{},
                                           std::vector<int32_t>{}, std::vector<TextBlock::LinkSpan>{}, ranges);
  Page page;
  page.elements.push_back(std::make_unique<PageLine>(std::move(block), 5, 100));
  return page;
}

// One column at x 200: four 8 px cells from y 0, text offsets 50 to 53.
VerticalPage verticalPage() {
  VerticalPage page;
  page.visibleTextOffset = 50;
  page.columnCount = 1;
  for (uint16_t i = 0; i < 4; i++) {
    VerticalGlyph glyph;
    glyph.codepoint = 0x6F22;  // 漢
    glyph.x = 200;
    glyph.y = static_cast<uint16_t>(i * 8);
    glyph.row = static_cast<uint8_t>(i);
    glyph.textOffsetLow = 50u + i;
    page.glyphs.push_back(glyph);
  }
  return page;
}

TEST_F(ReaderClippingsTest, NeighbouringWordsAreOneUnbrokenHighlight) {
  const Page page = horizontalPage();
  EXPECT_FALSE(clippings.drawHighlights(page, PAGE));
  clip(0, 7);  // "one two"
  EXPECT_TRUE(clippings.drawHighlights(page, PAGE));
  // Margins applied; the gap between the two words is filled, the third word is not.
  EXPECT_EQ(renderer.fills, (std::vector<Fill>{{15, 120, 24, 16}, {39, 120, 6, 16}, {45, 120, 24, 16}}));
}

TEST_F(ReaderClippingsTest, HighlightIsAsWideAsTheScaledText) {
  const Page page = horizontalPage();
  clip(8, 11);  // "six", the last word of the line
  renderer.faceScale = 2;
  EXPECT_TRUE(clippings.drawHighlights(page, PAGE));
  EXPECT_EQ(renderer.fills, (std::vector<Fill>{{75, 120, 48, 16}}));
}

TEST_F(ReaderClippingsTest, AnotherChaptersClippingIsNotShown) {
  const Page page = horizontalPage();
  clip(0, 7, SPINE + 1);
  EXPECT_FALSE(clippings.drawHighlights(page, PAGE));
  EXPECT_TRUE(renderer.fills.empty());
  EXPECT_EQ(clippings.indexAt(page, PAGE, 20, 125), -1);
}

TEST_F(ReaderClippingsTest, HitTestFindsTheClippingUnderTheFinger) {
  const Page page = horizontalPage();
  clip(0, 3);   // "one"
  clip(8, 11);  // "six"
  EXPECT_EQ(clippings.indexAt(page, PAGE, 20, 125), 0);
  EXPECT_EQ(clippings.indexAt(page, PAGE, 50, 125), -1);  // "two"
  EXPECT_EQ(clippings.indexAt(page, PAGE, 80, 125), 1);
  EXPECT_EQ(clippings.indexAt(page, PAGE, 20, 119), -1);  // above the line
}

TEST_F(ReaderClippingsTest, EegoA4DrawsTheHighlightInOneGrayPlane) {
  const Page page = horizontalPage();
  clip(0, 3);
  BoardConfig::eegoA4 = true;
  renderer.renderMode = GfxRenderer::GRAYSCALE_LSB;
  EXPECT_TRUE(clippings.drawHighlights(page, PAGE));
  EXPECT_EQ(renderer.pixels, 0);
  renderer.renderMode = GfxRenderer::GRAYSCALE_MSB;
  EXPECT_TRUE(clippings.drawHighlights(page, PAGE));
  EXPECT_EQ(renderer.pixels, 12 * 8);  // every second pixel of 24 x 16
  EXPECT_TRUE(renderer.fills.empty());
}

TEST_F(ReaderClippingsTest, VerticalHighlightAndHitTest) {
  const VerticalPage page = verticalPage();
  clip(51, 53);
  clippings.drawHighlights(page, PAGE);
  EXPECT_EQ(renderer.fills, (std::vector<Fill>{{210, 28, 8, 8}, {210, 36, 8, 8}}));
  EXPECT_EQ(clippings.indexAt(page, PAGE, 212, 22), -1);
  EXPECT_EQ(clippings.indexAt(page, PAGE, 212, 30), 0);
  EXPECT_EQ(clippings.indexAt(page, PAGE, 230, 30), -1);
}

TEST_F(ReaderClippingsTest, LiveSelectionIsDrawnUntilCleared) {
  const VerticalPage page = verticalPage();
  EXPECT_FALSE(clippings.hasLiveSelection());
  ReaderClippings::setLiveSelection(&clippings, 50, 51);
  EXPECT_TRUE(clippings.hasLiveSelection());
  clippings.drawHighlights(page, PAGE);
  EXPECT_EQ(renderer.fills, (std::vector<Fill>{{210, 20, 8, 8}}));
  EXPECT_EQ(clippings.indexAt(page, PAGE, 212, 22), -1);  // not a saved clipping

  renderer.fills.clear();
  ReaderClippings::setLiveSelection(&clippings, UINT32_MAX, 0);
  EXPECT_FALSE(clippings.hasLiveSelection());
  clippings.drawHighlights(page, PAGE);
  EXPECT_TRUE(renderer.fills.empty());
}

TEST_F(ReaderClippingsTest, SaveStoresThePagesOfTheSelection) {
  ClippingResult selection;
  selection.text = "text";
  selection.startPageOffset = 1;
  selection.endPageOffset = 2;
  clippings.save({SPINE, 4, 10, 77, "Book", "Author", "Chapter"}, selection, 9);
  ASSERT_EQ(CLIPPINGS.clippingCount(), 1u);
  const Clipping& saved = *CLIPPINGS.clippingAt(0);
  EXPECT_EQ(saved.startPage, 5);
  EXPECT_EQ(saved.endPage, 6);
  EXPECT_EQ(saved.pageCount, 10);
  EXPECT_EQ(saved.paragraphIndex, 9);
  EXPECT_EQ(saved.layoutSignature, 77u);
  EXPECT_EQ(exportedPage, 6);  // the start page, counted from 1
}

TEST_F(ReaderClippingsTest, MessageTellsTheOutcome) {
  clip(0, 3);
  EXPECT_EQ(clippings.messageText(), StrId::STR_CLIPPING_SAVED);
  exportSucceeds = false;
  clip(4, 7);
  EXPECT_EQ(clippings.messageText(), StrId::STR_CLIPPING_EXPORT_FAILED);
  clippings.removeAt(0);
  EXPECT_EQ(clippings.messageText(), StrId::STR_CLIPPING_REMOVED);
  EXPECT_EQ(CLIPPINGS.clippingCount(), 1u);
  clippings.removeAt(5);
  EXPECT_EQ(clippings.messageText(), StrId::STR_CLIPPING_DELETE_FAILED);
  CLIPPINGS.unload();
  clip(4, 7);
  EXPECT_EQ(clippings.messageText(), StrId::STR_CLIPPING_FAILED);
}

TEST_F(ReaderClippingsTest, MessageExpiresOnce) {
  EXPECT_FALSE(clippings.expireMessage(2500));
  clippings.showMessage(StrId::STR_LOW_MEMORY_RETRY);
  fakeMillis += 2499;
  EXPECT_FALSE(clippings.expireMessage(2500));
  EXPECT_TRUE(clippings.messageVisible());
  fakeMillis += 1;
  EXPECT_TRUE(clippings.expireMessage(2500));
  EXPECT_FALSE(clippings.messageVisible());
  EXPECT_FALSE(clippings.expireMessage(2500));
}

}  // namespace
