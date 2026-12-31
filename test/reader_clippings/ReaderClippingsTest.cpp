#include <Arduino.h>
#include <BoardConfig.h>
#include <Epub/Page.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ClippingStore.h"
#include "ReaderClippings.h"
#include "TestPages.h"
#include "activities/ActivityResult.h"
#include "clippings/ClippingsManager.h"

// Page.cpp also draws images; these tests have none.
void ImageBlock::render(GfxRenderer&, int, int) {}
bool ImageBlock::serialize(serialization::BufferedFileWriter&) { return false; }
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

// "two" is drawn at double size: its line moves down by one ascender (12 px) and it keeps the line's baseline.
TEST_F(ReaderClippingsTest, HighlightCoversAnEnlargedWordAndItsLine) {
  const Page page = horizontalPage({0, -512, 0});
  page.render(renderer, PAGE.fontId, PAGE.marginLeft, PAGE.marginTop);
  ASSERT_EQ(renderer.drawnWords.size(), 3u);
  EXPECT_EQ(renderer.drawnWords[0].y, 132);
  EXPECT_EQ(renderer.drawnWords[1].y, 120);
  clip(0, 11);
  EXPECT_TRUE(clippings.drawHighlights(page, PAGE));
  // The gaps are as high as the smaller word.
  EXPECT_EQ(renderer.fills,
            (std::vector<Fill>{{15, 132, 24, 16}, {39, 132, 6, 16}, {45, 120, 30, 32}, {75, 132, 24, 16}}));
  EXPECT_EQ(clippings.indexAt(page, PAGE, 20, 125), -1);  // above "one"
  EXPECT_EQ(clippings.indexAt(page, PAGE, 20, 147), 0);
  EXPECT_EQ(clippings.indexAt(page, PAGE, 50, 122), 0);
}

TEST_F(ReaderClippingsTest, HighlightFollowsTheLineWhenRubyIsHidden) {
  const Page page = horizontalPage({}, {"a", "", ""});
  clip(0, 3);
  for (const bool hideRuby : {false, true}) {
    ClippingPage at = PAGE;
    at.hideRuby = hideRuby;
    renderer.fills.clear();
    renderer.drawnWords.clear();
    page.render(renderer, at.fontId, at.marginLeft, at.marginTop, hideRuby);
    EXPECT_TRUE(clippings.drawHighlights(page, at));
    const int y = hideRuby ? 120 : 126;
    // The ruby is drawn right after its word.
    ASSERT_FALSE(renderer.drawnWords.empty());
    EXPECT_EQ(renderer.drawnWords[0].y, y);
    EXPECT_EQ(renderer.fills, (std::vector<Fill>{{15, y, 24, 16}}));
    EXPECT_EQ(clippings.indexAt(page, at, 20, y), 0);
    EXPECT_EQ(clippings.indexAt(page, at, 20, y - 1), -1);
  }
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

// A page drawn while its chapter is laid out: the page count is not known yet.
constexpr ClippingPage DURING_LAYOUT{SPINE, 4, 0, 77, /*fontId=*/1, /*marginTop=*/20, /*marginLeft=*/10};

TEST_F(ReaderClippingsTest, HighlightsWithTextOffsetsAreDrawnDuringTheLayout) {
  const VerticalPage page = verticalPage();
  clip(51, 53);
  const uint32_t cells = clippings.drawHighlights(page, DURING_LAYOUT);
  EXPECT_EQ(renderer.fills, (std::vector<Fill>{{210, 28, 8, 8}, {210, 36, 8, 8}}));
  // Nothing changes when the chapter is ready, so the page is not drawn again.
  EXPECT_NE(cells, 0u);
  EXPECT_EQ(clippings.highlightedCells(page, PAGE), cells);
  EXPECT_EQ(renderer.fills.size(), 2u);  // counting draws nothing
}

TEST_F(ReaderClippingsTest, AClippingWithOnlyPageNumbersWaitsForThePageCount) {
  const VerticalPage page = verticalPage();
  ClippingResult selection;
  selection.text = "text";
  selection.startWordIndex = 1;
  selection.endWordIndex = 2;
  clippings.save({SPINE, PAGE.page, PAGE.pageCount, PAGE.layoutSignature, "Book", "Author", "Chapter"}, selection, 0);
  EXPECT_EQ(clippings.drawHighlights(page, DURING_LAYOUT), 0u);
  EXPECT_FALSE(ReaderClippings::hasPageNumberClipping(DURING_LAYOUT));
  EXPECT_TRUE(renderer.fills.empty());
  EXPECT_NE(clippings.highlightedCells(page, PAGE), 0u);
  EXPECT_TRUE(ReaderClippings::hasPageNumberClipping(PAGE));
  EXPECT_FALSE(ReaderClippings::hasPageNumberClipping({SPINE, 5, 10, 77}));
}

TEST_F(ReaderClippingsTest, AnUncheckedClippingWaitsForItsCheck) {
  const VerticalPage page = verticalPage();
  clip(51, 53);
  const_cast<Clipping*>(CLIPPINGS.clippingAt(0))->offsetsChecked = false;  // as read from an older file
  EXPECT_EQ(clippings.drawHighlights(page, PAGE), 0u);
  EXPECT_EQ(clippings.indexAt(page, PAGE, 212, 30), -1);
  CLIPPINGS.setOffsetsChecked(0, 50, 51);
  EXPECT_NE(clippings.highlightedCells(page, PAGE), 0u);
}

// The last glyph can be a gaiji, whose offset is that of the next page's first character.
TEST_F(ReaderClippingsTest, TheLastCellWaitsWhenItsTextIsNotKnown) {
  VerticalPage page = verticalPage();
  clip(53, 60);
  EXPECT_EQ(clippings.drawHighlights(page, DURING_LAYOUT), 0u);
  VerticalGlyph image;  // an inline image after it has no text
  image.codepoint = VerticalParsedText::IMAGE_MARKER_BASE;
  page.glyphs.push_back(image);
  EXPECT_EQ(clippings.drawHighlights(page, DURING_LAYOUT), 0u);
  page.nextPageTextOffset = 53;  // it is a gaiji
  EXPECT_EQ(clippings.highlightedCells(page, PAGE), 0u);
  page.nextPageTextOffset = 54;
  EXPECT_NE(clippings.highlightedCells(page, PAGE), 0u);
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
