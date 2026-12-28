#include <Epub/BookFontMap.h>
#include <Epub/Kinsoku.h>
#include <Epub/RubySize.h>
#include <Epub/VerticalGuidelines.h>
#include <Epub/VerticalParsedText.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <Utf8.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

#include "Epub/css/CssStyle.h"

namespace {

// 100x200 viewport with the fixture's 20px em: 5 columns of 10 rows per page.
constexpr uint16_t VIEWPORT_W = 100;
constexpr uint16_t VIEWPORT_H = 200;
constexpr char TEN[] = "あいうえおかきくけこ";

std::vector<VerticalPage> layout(const std::vector<std::string>& paragraphs) {
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  for (const auto& p : paragraphs) text.addParagraph(p);
  return text.layoutPages();
}

const VerticalGlyph* firstGlyphOf(const VerticalPage& page, const uint32_t cp) {
  for (const auto& g : page.glyphs) {
    if (g.codepoint == cp) return &g;
  }
  return nullptr;
}

std::string fullPage(const char* lastColumn) { return std::string(TEN) + TEN + TEN + TEN + lastColumn; }

}  // namespace

TEST(VerticalPageBreak, ParagraphAfterFullLastColumnStartsInFirstColumn) {
  const auto pages = layout({fullPage("人物なのだかきくけ。"), "今やらなければ"});
  ASSERT_EQ(pages.size(), 2u);
  ASSERT_EQ(pages[0].columnCount, 5);
  ASSERT_EQ(pages[0].rowsPerColumn, 10);
  const VerticalGlyph* head = firstGlyphOf(pages[1], U'今');
  ASSERT_NE(head, nullptr);
  EXPECT_EQ(head->column, 0);
  EXPECT_EQ(head->row, 0);
}

TEST(VerticalPageBreak, ParagraphAfterHangingFullStopStartsInFirstColumn) {
  // The 。 hangs past the foot of the page's last column (burasage).
  const auto pages = layout({fullPage("人物なのだかきくけこ。"), "今やらなければ"});
  ASSERT_EQ(pages.size(), 2u);
  const VerticalGlyph* stop = firstGlyphOf(pages[0], U'。');
  ASSERT_NE(stop, nullptr);
  EXPECT_EQ(stop->column, 4);
  const VerticalGlyph* head = firstGlyphOf(pages[1], U'今');
  ASSERT_NE(head, nullptr);
  EXPECT_EQ(head->column, 0);
  EXPECT_EQ(head->row, 0);
}

TEST(VerticalPageBreak, AFullInternalHeapDropsNothingWithPsram) {
  const std::string text = fullPage(TEN) + fullPage(TEN) + TEN;
  fake::largestBlock = 1024;
  fake::psramBlock = size_t{1} << 20;
  GfxRenderer renderer;
  VerticalParsedText layoutOnPsram(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  layoutOnPsram.addParagraph(text);
  const auto pages = layoutOnPsram.layoutPages();
  fake::largestBlock = size_t{1} << 30;
  fake::psramBlock = 0;
  EXPECT_FALSE(layoutOnPsram.everDroppedForHeap());
  EXPECT_FALSE(layoutOnPsram.everSplitForHeap());
  ASSERT_EQ(pages.size(), 3u);
  EXPECT_EQ(pages[0].glyphs.size(), 50u);
  EXPECT_EQ(pages[1].glyphs.size(), 50u);
  EXPECT_EQ(pages[2].glyphs.size(), 10u);
}

TEST(VerticalPageBreak, ParagraphMidPageStillStartsFreshColumn) {
  const auto pages = layout({"あいう。", "今やら"});
  ASSERT_EQ(pages.size(), 1u);
  const VerticalGlyph* head = firstGlyphOf(pages[0], U'今');
  ASSERT_NE(head, nullptr);
  EXPECT_EQ(head->column, 1);
  EXPECT_EQ(head->row, 0);
}

TEST(VerticalPageBreak, ShortenedColumnSpreadsAtMostAnEighthEmPerGap) {
  // た。…… may not be split, so all three move on and leave column 0 three rows short.
  const auto pages = layout({"あいうえおかきた。……と", std::string(TEN)});
  ASSERT_FALSE(pages.empty());
  std::vector<int> ys;
  for (const auto& g : pages[0].glyphs) {
    if (g.column == 0) ys.push_back(g.y);
  }
  ASSERT_EQ(ys.size(), 7u);
  int fullPitch = 0;  // pitch of the full column 2
  for (const auto& g : pages[0].glyphs) {
    if (g.column == 2 && g.row == 1) fullPitch = g.y;
  }
  ASSERT_GT(fullPitch, 0);
  constexpr int EM = 20;
  for (size_t i = 1; i < ys.size(); i++)
    EXPECT_LE(ys[i] - ys[i - 1], fullPitch + EM / 8 + 1) << "gap " << i;  // +1: rounding
}

TEST(VerticalPageBreak, APageBeforeAnImageSpreadsItsColumnsLikeTheLastPage) {
  // た。…… moves to the second column as one and leaves the first three rows short.
  const std::string paragraph = "あいうえおかきた。……と";
  const auto lastPage = layout({paragraph});
  ASSERT_EQ(lastPage.size(), 1u);

  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  text.addParagraph(paragraph);
  ASSERT_TRUE(text.layoutPages(nullptr, nullptr, /*isFinalFlush=*/false).empty());
  text.reset();
  VerticalPage beforeImage;
  ASSERT_TRUE(text.finalizePendingPage(beforeImage));
  const auto tops = [](const VerticalPage& page) {
    std::vector<int> ys;
    for (const auto& g : page.glyphs) ys.push_back(g.y);
    return ys;
  };
  EXPECT_EQ(tops(beforeImage), tops(lastPage[0]));

  // The page after the image starts on its own: its short line is not spread.
  text.addParagraph("さしす");
  const auto after = text.layoutPages();
  ASSERT_EQ(after.size(), 1u);
  EXPECT_EQ(tops(after[0]), tops(layout({"さしす"})[0]));
}

TEST(VerticalPageBreak, OpeningBracketNeverEndsAColumn) {
  // Each case puts 「 on the last row of the first column.
  for (const char* paragraph : {"あいうえおかきくけ「こ」", "あいうえおかきく。「こ」", "あいうえおかきく、「こ」",
                                "あいうえおかき。「こ」さしすせそ", "あいうえおかきくけこさしすせそたちつ。「て」"}) {
    const auto pages = layout({paragraph});
    ASSERT_FALSE(pages.empty());
    for (const auto& g : pages[0].glyphs) {
      if (g.codepoint != U'「') continue;
      const bool lastRow = g.row + 1 >= pages[0].rowsPerColumn;
      EXPECT_FALSE(lastRow) << paragraph << ": 「 at column " << g.column << " row " << g.row;
    }
  }
}

TEST(VerticalPageBreak, LineHeadBracketGivesNothingToASqueeze) {
  // 「 is set flush to the column head, its leading half em already taken. The 」 after the ninth
  // character does not fit, and the squeeze that would pull it in has nothing left to take from 「:
  // taking that half em again printed あ over the bracket.
  const auto pages = layout({"「あいうえおかきくけ」さ"});
  ASSERT_FALSE(pages.empty());
  const VerticalGlyph* bracket = firstGlyphOf(pages[0], U'「');
  const VerticalGlyph* next = firstGlyphOf(pages[0], U'あ');
  ASSERT_NE(bracket, nullptr);
  ASSERT_NE(next, nullptr);
  ASSERT_EQ(bracket->lineHeadFlush, 1u);
  ASSERT_EQ(next->column, bracket->column);
  constexpr int EM = 20;
  EXPECT_GE(next->y, bracket->y + EM / 2);
}

TEST(VerticalPageBreak, OpeningBracketMovesWithRubyGroupThatBreaksColumn) {
  // 「 lands on row 7; the ruby group after it needs three rows, so it moves to the next column and
  // must take the bracket with it (device photo: 「 left at the foot before 養父母).
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  text.setRubyShown(true);
  VerticalParsedText::RubyRun before;
  before.baseText = "あいうえおかさ「";
  VerticalParsedText::RubyRun ruby;
  ruby.baseText = "養父母";
  ruby.rubyText = "ふたり";
  VerticalParsedText::RubyRun after;
  after.baseText = "のことは";
  text.addAnnotatedParagraph({before, ruby, after});
  const auto pages = text.layoutPages();
  ASSERT_FALSE(pages.empty());
  const VerticalGlyph* bracket = firstGlyphOf(pages[0], U'「');
  const VerticalGlyph* base = firstGlyphOf(pages[0], U'養');
  ASSERT_NE(bracket, nullptr);
  ASSERT_NE(base, nullptr);
  EXPECT_EQ(bracket->column, base->column);
  EXPECT_EQ(bracket->row + 1, base->row);
}

TEST(VerticalPageBreak, OpeningBracketFollowsRubyGroupOntoTheNextPage) {
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  text.setRubyShown(true);
  VerticalParsedText::RubyRun before;
  before.baseText = std::string(TEN) + TEN + TEN + TEN + "あいうえおかさ「";
  VerticalParsedText::RubyRun ruby;
  ruby.baseText = "養父母";
  ruby.rubyText = "ふたり";
  text.addAnnotatedParagraph({before, ruby});
  const auto pages = text.layoutPages();
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(firstGlyphOf(pages[0], U'「'), nullptr);
  const VerticalGlyph* bracket = firstGlyphOf(pages[1], U'「');
  ASSERT_NE(bracket, nullptr);
  EXPECT_EQ(bracket->column, 0);
  EXPECT_EQ(bracket->row, 0);
}

namespace {

// One styled block holding two paragraphs ("あい", "うえお"), ending with the chapter.
std::vector<VerticalPage> layoutBlock(const VerticalBlockParams& params) {
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  text.markBlockStart(params);
  text.addParagraph("あい");
  text.addParagraph("うえお");
  text.markBlockEnd();
  return text.layoutPages(nullptr, nullptr, true);
}

}  // namespace

TEST(VerticalPageBreak, BlockCentredAlongTheColumnKeepsItsColumnsStartingTogether) {
  VerticalBlockParams params;
  params.blockAlign = VerticalBlockParams::BlockAlign::Center;
  const auto pages = layoutBlock(params);
  ASSERT_EQ(pages.size(), 1u);
  // Three rows used of ten: the block moves down (10 - 3) / 2 = 3 rows, both columns alike.
  EXPECT_EQ(firstGlyphOf(pages[0], U'あ')->y, 3 * 20);
  EXPECT_EQ(firstGlyphOf(pages[0], U'う')->y, 3 * 20);
}

TEST(VerticalPageBreak, BlockPushedToTheFootEndsWithItsLongestColumn) {
  VerticalBlockParams params;
  params.blockAlign = VerticalBlockParams::BlockAlign::End;
  const auto pages = layoutBlock(params);
  ASSERT_EQ(pages.size(), 1u);
  EXPECT_EQ(firstGlyphOf(pages[0], U'う')->y, 7 * 20);
  EXPECT_EQ(firstGlyphOf(pages[0], U'あ')->y, 7 * 20);
}

TEST(VerticalPageBreak, EndAlignedColumnsEachEndAtTheFoot) {
  VerticalBlockParams params;
  params.alignEnd = true;
  const auto pages = layoutBlock(params);
  ASSERT_EQ(pages.size(), 1u);
  EXPECT_EQ(firstGlyphOf(pages[0], U'い')->y, 9 * 20);
  EXPECT_EQ(firstGlyphOf(pages[0], U'お')->y, 9 * 20);
}

TEST(VerticalPageBreak, EndAlignedFullColumnWithAHangingStopStaysPut) {
  // A framed block's columns are a row short of the foot: nine cells and a 。 hanging past them.
  const auto layoutFramed = [](const bool alignEnd) {
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
    VerticalBlockParams params;
    params.borderEdges = 1;
    params.alignEnd = alignEnd;
    text.markBlockStart(params);
    text.addParagraph("人物なのだかきくけ。");
    text.markBlockEnd();
    return text.layoutPages(nullptr, nullptr, true);
  };
  const auto plain = layoutFramed(false);
  const auto aligned = layoutFramed(true);
  ASSERT_EQ(aligned.size(), 1u);
  ASSERT_EQ(plain.size(), 1u);
  const VerticalGlyph* stop = firstGlyphOf(aligned[0], U'。');
  ASSERT_NE(stop, nullptr);
  ASSERT_EQ(stop->column, firstGlyphOf(aligned[0], U'人')->column) << "the 。 must hang in the same column";
  EXPECT_EQ(firstGlyphOf(aligned[0], U'人')->y, firstGlyphOf(plain[0], U'人')->y);
  EXPECT_EQ(firstGlyphOf(aligned[0], U'物')->y, firstGlyphOf(plain[0], U'物')->y);
}

namespace {

std::vector<VerticalPage> layoutOneBlock(const VerticalBlockParams& params, const char* paragraph) {
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  text.markBlockStart(params);
  text.addParagraph(paragraph);
  text.markBlockEnd();
  return text.layoutPages(nullptr, nullptr, true);
}

}  // namespace

TEST(VerticalPageBreak, UnframedBlockColumnsRunToTheFoot) {
  VerticalBlockParams params;
  params.startEm = 0.0f;
  params.alignEnd = true;
  const auto pages = layoutOneBlock(params, TEN);  // ten cells in a ten-row column
  ASSERT_EQ(pages.size(), 1u);
  for (const auto& g : pages[0].glyphs) EXPECT_EQ(g.column, 0) << "no foot reserve without a frame";
}

TEST(VerticalPageBreak, EndAlignedIndentedHangingColumnDoesNotMoveUp) {
  VerticalBlockParams params;
  params.borderEdges = 1;
  params.startEm = 1.0f;
  const auto plain = layoutOneBlock(params, "人物なのだかきく。");  // eight cells from row 1, then a hanging 。
  params.alignEnd = true;
  const auto aligned = layoutOneBlock(params, "人物なのだかきく。");
  ASSERT_EQ(plain.size(), 1u);
  ASSERT_EQ(aligned.size(), 1u);
  EXPECT_EQ(firstGlyphOf(aligned[0], U'人')->y, firstGlyphOf(plain[0], U'人')->y);
  EXPECT_EQ(firstGlyphOf(aligned[0], U'。')->y, firstGlyphOf(plain[0], U'。')->y);
}

TEST(VerticalPageBreak, EndAlignedSidewaysRunStaysAboveTheFoot) {
  VerticalBlockParams params;
  params.alignEnd = true;
  const auto pages = layoutOneBlock(params, "あいabcdefgh");
  ASSERT_EQ(pages.size(), 1u);
  GfxRenderer renderer;
  for (const auto& g : pages[0].glyphs) {
    if (g.renderKind != VerticalGlyph::RotatedRun) continue;
    const int length = renderer.getRenderAdvanceX(0, pages[0].glyphText(g), EpdFontFamily::REGULAR);
    EXPECT_LE(g.y + length, VIEWPORT_H) << "the whole run ends inside the column";
    EXPECT_GT(g.y, 0) << "and it did move toward the foot";
  }
}

TEST(VerticalPageBreak, FrameOfABlockFillingItsLastColumnEndsThere) {
  VerticalBlockParams params;
  params.borderEdges = 0x0F;
  const auto partial = layoutOneBlock(params, "あいうえお");
  const auto full = layoutOneBlock(params, "あいうえおかきくけ");  // a framed column holds nine
  ASSERT_EQ(partial.size(), 1u);
  ASSERT_EQ(full.size(), 1u);
  ASSERT_EQ(partial[0].boxes.size(), 1u);
  ASSERT_EQ(full[0].boxes.size(), 1u);
  EXPECT_EQ(full[0].boxes[0].w, partial[0].boxes[0].w) << "one column of text, one column of frame";
}

namespace {
constexpr int EM = 20;

// The glyph after the first occurrence of `cp` in the same column.
const VerticalGlyph* glyphAfter(const VerticalPage& page, const uint32_t cp) {
  for (size_t i = 0; i + 1 < page.glyphs.size(); i++) {
    if (page.glyphs[i].codepoint == cp && page.glyphs[i + 1].column == page.glyphs[i].column) {
      return &page.glyphs[i + 1];
    }
  }
  return nullptr;
}
}  // namespace

// An opening bracket's ink fills the end of its em; 。、，． and closing brackets fill the start of
// theirs. Nothing between them can close up, or the mark is drawn on the bracket.
TEST(VerticalPageBreak, MarkAfterOpeningBracketKeepsItsOwnEm) {
  struct Case {
    const char* text;
    uint32_t open;
  };
  for (const Case c : {Case{"あい（．）う", 0xFF08}, Case{"あい（，）う", 0xFF08}, Case{"あい（。）う", 0xFF08},
                       Case{"あい「。」う", 0x300C}, Case{"あい「、」う", 0x300C}, Case{"あい（）う", 0xFF08},
                       Case{"あい「」う", 0x300C}, Case{"あい【】う", 0x3010}}) {
    const auto pages = layout({c.text});
    ASSERT_EQ(pages.size(), 1u) << c.text;
    const VerticalGlyph* open = firstGlyphOf(pages[0], c.open);
    const VerticalGlyph* next = glyphAfter(pages[0], c.open);
    ASSERT_NE(open, nullptr) << c.text;
    ASSERT_NE(next, nullptr) << c.text;
    // Ink-aligned marks sit a couple of pixels above their cell top; a close-up would put them half
    // an em into the bracket.
    EXPECT_GE(next->y, open->y + EM - 3) << c.text;
  }
}

// The pairs that do have space between them still close up by half an em (JLREQ 3.1.4).
TEST(VerticalPageBreak, PunctuationPairsWithSpaceStillCloseUp) {
  {
    const auto pages = layout({"あい、「う"});
    const VerticalGlyph* open = firstGlyphOf(pages[0], 0x300C);
    ASSERT_NE(open, nullptr);
    EXPECT_EQ(open->y, 2 * EM + EM / 2) << "、「 shares an em";
  }
  {
    const auto pages = layout({"あい「『う』」"});
    const VerticalGlyph* outer = firstGlyphOf(pages[0], 0x300C);
    const VerticalGlyph* inner = firstGlyphOf(pages[0], 0x300E);
    ASSERT_NE(outer, nullptr);
    ASSERT_NE(inner, nullptr);
    EXPECT_EQ(inner->y, outer->y + EM / 2) << "「『 is set solid";
  }
}

// Room for first-column ruby comes only out of the width left over after whole columns: a wider
// request than the leftover moves the columns by the leftover and never drops one.
TEST(VerticalPageBreak, RubyRoomNeverCostsAColumn) {
  constexpr uint16_t WIDTH = 5 * 20 + 5;  // five 20px columns, 5px left over (no column gap here)
  struct Case {
    int paddingPx;
    int firstColumnX;
  };
  for (const Case c : {Case{0, WIDTH - 20}, Case{3, WIDTH - 3 - 20}, Case{12, WIDTH - 5 - 20}}) {
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, WIDTH, VIEWPORT_H);
    text.setRightPaddingPx(c.paddingPx);
    text.addParagraph(std::string(TEN) + TEN + TEN + TEN + TEN + TEN);  // six columns of text
    const auto pages = text.layoutPages();
    ASSERT_FALSE(pages.empty());
    uint16_t lastColumn = 0;
    for (const auto& g : pages[0].glyphs) {
      lastColumn = std::max<uint16_t>(lastColumn, g.column);
      if (g.column == 0 && g.row == 0) EXPECT_EQ(g.x, c.firstColumnX) << "padding " << c.paddingPx;
    }
    EXPECT_EQ(lastColumn, 4) << "padding " << c.paddingPx << " keeps all five columns";
  }
}

TEST(VerticalPageBreak, LargeFuriganaKeepsTheColumnGapAtLeastTheRubyWidth) {
  constexpr int EM = 20;
  constexpr int TIGHT = 2;  // quarter ems: the narrowest gap with ruby
  // Half size keeps the half-em gap the ruby has always used.
  EXPECT_EQ(ruby::verticalColumnGapPx(EM, TIGHT, true, ruby::HALF), EM / 2);
  for (uint8_t size = 0; size < ruby::SIZE_COUNT; size++) {
    const uint16_t scale = ruby::scaleForSize(size);
    const int gap = ruby::verticalColumnGapPx(EM, TIGHT, true, scale);
    EXPECT_GE(gap, ruby::partUp(EM, scale)) << "size " << int(size);

    // Laid out with that gap, the column to the left starts past the first column's ruby.
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, 200, VIEWPORT_H);
    text.setRubyShown(true);
    text.setRubyScale(scale);
    text.setColumnGapPx(gap);
    text.addParagraph(std::string(TEN) + TEN);
    const auto pages = text.layoutPages();
    ASSERT_FALSE(pages.empty());
    const VerticalGlyph* first = nullptr;
    const VerticalGlyph* second = nullptr;
    for (const auto& g : pages[0].glyphs) {
      if (g.column == 0 && !first) first = &g;
      if (g.column == 1 && !second) second = &g;
    }
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_GE(first->x - (second->x + EM), ruby::partUp(EM, scale)) << "size " << int(size);
  }
}

TEST(VerticalPageBreak, LargerFuriganaSpacesALongReadingFurtherDownTheColumn) {
  const auto rowAfterGroup = [](const uint16_t scale) {
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
    text.setRubyShown(true);
    text.setRubyScale(scale);
    VerticalParsedText::RubyRun base;
    base.baseText = "漢";
    base.rubyText = "かんじかんじ";  // six ruby characters over one base
    VerticalParsedText::RubyRun after;
    after.baseText = "の";
    text.addAnnotatedParagraph({base, after});
    const auto pages = text.layoutPages();
    const VerticalGlyph* g = pages.empty() ? nullptr : firstGlyphOf(pages[0], U'の');
    return g ? static_cast<int>(g->row) : -1;
  };
  const int half = rowAfterGroup(ruby::HALF);
  const int seventy = rowAfterGroup(ruby::scaleForSize(3));
  ASSERT_GE(half, 0);
  EXPECT_GT(seventy, half);
}

namespace {

VerticalParsedText::RubyRun linkRun(const char* text, const uint8_t linkId) {
  VerticalParsedText::RubyRun run;
  run.baseText = text;
  run.linkId = linkId;
  return run;
}

std::vector<VerticalPage> layoutRuns(const std::vector<VerticalParsedText::RubyRun>& runs) {
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
  text.addAnnotatedParagraph(runs);
  return text.layoutPages();
}

}  // namespace

TEST(VerticalLinks, CharactersCarryTheirLink) {
  const auto pages = layoutRuns({linkRun("本文", 0), linkRun("注釈", 7), linkRun("後", 0)});
  ASSERT_EQ(pages.size(), 1u);
  ASSERT_EQ(pages[0].glyphs.size(), 5u);
  const std::vector<unsigned> expected = {0, 0, 7, 7, 0};
  for (size_t i = 0; i < expected.size(); i++) EXPECT_EQ(pages[0].glyphs[i].linkId, expected[i]) << i;
}

TEST(VerticalLinks, NoteNumberStaysJoinedToItsWord) {
  const auto pages = layoutRuns({linkRun("word", 0), linkRun("5", 3), linkRun("後", 0)});
  ASSERT_EQ(pages.size(), 1u);
  ASSERT_EQ(pages[0].glyphs.size(), 2u);
  EXPECT_EQ(pages[0].glyphTextStr(pages[0].glyphs[0]), "word5");
  EXPECT_EQ(pages[0].glyphs[0].linkId, 3u);
}

TEST(VerticalLinks, LinksSideBySideAreSeparateRuns) {
  const auto pages = layoutRuns({linkRun("ab", 3), linkRun("cd", 4)});
  ASSERT_EQ(pages.size(), 1u);
  ASSERT_EQ(pages[0].glyphs.size(), 2u);
  EXPECT_EQ(pages[0].glyphs[0].linkId, 3u);
  EXPECT_EQ(pages[0].glyphs[1].linkId, 4u);
}

TEST(VerticalLinks, ANumberAfterASpaceStaysWholeBeforeAUnitInAnotherLink) {
  const auto pages = layoutRuns({linkRun("第", 0), linkRun(" 11", 3), linkRun("km", 4)});
  ASSERT_EQ(pages.size(), 1u);
  ASSERT_EQ(pages[0].glyphs.size(), 3u);
  EXPECT_EQ(pages[0].glyphTextStr(pages[0].glyphs[1]), "11");
  EXPECT_EQ(pages[0].glyphTextStr(pages[0].glyphs[2]), "km");
}

namespace {
VerticalParsedText::RubyRun sizedRun(const char* text, const uint8_t scale8) {
  VerticalParsedText::RubyRun run;
  run.baseText = text;
  run.scale8 = scale8;
  return run;
}

// Ink along the column. The fixture's ink fills 2..18 of a 20px cell, upright or sideways.
struct InkSpan {
  int column, top, bottom, scale8;
};
std::vector<InkSpan> inkSpans(const VerticalPage& page) {
  std::vector<InkSpan> spans;
  for (const auto& g : page.glyphs) {
    int length = GfxRenderer::EM;
    if (g.renderKind == VerticalGlyph::RotatedRun) {
      length = GfxRenderer().getRenderAdvanceX(0, page.glyphText(g), EpdFontFamily::REGULAR);
    }
    spans.push_back({g.column, g.y + 2 * g.scale8 / 8, g.y + (length - 2) * g.scale8 / 8, g.scale8});
  }
  return spans;
}

std::vector<VerticalPage> layoutSized(const std::vector<VerticalParsedText::RubyRun>& runs, const uint16_t height) {
  GfxRenderer renderer;
  VerticalParsedText text(renderer, 0, 400, height);
  text.addAnnotatedParagraph(runs);
  return text.layoutPages();
}
}  // namespace

// A sideways word or number set in another size than the text around it: what follows starts after its ink,
// no more than the quarter em and the white of the two glyphs further on.
TEST(VerticalSizedRuns, TextAfterARunFollowsItsInk) {
  for (const char* word : {"Large", "Large words", "12345", "10km"}) {
    for (uint8_t scale8 = 4; scale8 <= 24; scale8++) {
      for (const uint8_t around : {8, 6, 12}) {
        const auto pages = layoutSized({sizedRun("あいう", around), sizedRun(word, scale8), sizedRun("えおか", around)},
                                       1200);  // one column
        ASSERT_EQ(pages.size(), 1u);
        const auto ink = inkSpans(pages[0]);
        for (size_t i = 1; i < ink.size(); i++) {
          if (ink[i].column != ink[i - 1].column) continue;
          const int gap = ink[i].top - ink[i - 1].bottom;
          EXPECT_GE(gap, -1) << word << " at " << int(scale8) << " in " << int(around) << ", glyph " << i;
          EXPECT_LE(gap, 7 * ink[i].scale8 / 8 + 7 * ink[i - 1].scale8 / 8 + 1)
              << word << " at " << int(scale8) << " in " << int(around) << ", glyph " << i;
        }
      }
    }
  }
}

// A phrase too long for the rest of its column goes on in the next one, and no part of it leaves the column.
TEST(VerticalSizedRuns, ASplitRunStaysInItsColumns) {
  for (uint8_t scale8 = 4; scale8 <= 16; scale8++) {
    const auto pages = layoutSized(
        {sizedRun("あいうえおかき", 8), sizedRun("one two six ten one two six", scale8), sizedRun("くけこ", 8)}, 400);
    std::string text;
    for (const auto& page : pages) {
      const auto ink = inkSpans(page);
      for (size_t i = 0; i < ink.size(); i++) {
        EXPECT_LE(ink[i].bottom, 400) << int(scale8);
        if (i > 0 && ink[i].column == ink[i - 1].column) EXPECT_GE(ink[i].top, ink[i - 1].bottom - 1) << int(scale8);
        if (page.glyphs[i].codepoint == 0) text += std::string(page.glyphText(page.glyphs[i])) + " ";
      }
    }
    EXPECT_EQ(text, "one two six ten one two six ") << int(scale8);
  }
}

// A larger character after the run may go to the next column: the run ends at the foot all the same.
TEST(VerticalSizedRuns, ARunBeforeLargerTextEndsAtTheFoot) {
  for (int before = 1; before <= 17; before++) {
    std::string kana;
    for (int i = 0; i < before; i++) kana += "あ";
    const auto pages = layoutSized({sizedRun(kana.c_str(), 8), sizedRun("abc", 8), sizedRun("いう", 63)}, 400);
    for (const auto& page : pages) {
      const auto ink = inkSpans(page);
      for (size_t i = 0; i < ink.size(); i++) {
        if (page.glyphs[i].renderKind == VerticalGlyph::RotatedRun) EXPECT_LE(ink[i].bottom, 402) << before;
      }
    }
  }
}

// Dots of another size than the text above them push the text after them down only as far as their own ink needs.
TEST(VerticalSizedRuns, SizedEllipsisKeepsTheTextAfterItClose) {
  for (const uint8_t scale8 : {4, 8, 12, 16}) {
    const auto pages = layoutSized({sizedRun("あいうえお", 8), sizedRun("……", scale8), sizedRun("かき", 8)}, 1200);
    ASSERT_EQ(pages.size(), 1u);
    const auto& glyphs = pages[0].glyphs;
    ASSERT_EQ(glyphs.size(), 9u);
    const int cell = 20 * scale8 / 8;
    EXPECT_NEAR(glyphs[7].y, glyphs[6].y + cell, 8) << int(scale8);
  }
}

// Larger text that does not fit the rest of its column starts the next one, with an opening bracket before it. Only
// 。 and 、 may hang below the foot. No character is lost, changes its size or is drawn over another.
TEST(VerticalSizedRuns, LargerTextStaysAboveTheFoot) {
  constexpr int HEIGHT = 400;
  // `larger` after `before` characters and `last`, on pages of four columns of 20.
  const auto check = [](const int before, const std::string& last, const std::string& larger, const uint8_t scale8) {
    std::string kana;
    for (int i = 0; i < before; i++) kana += "あ";
    kana += last;
    SCOPED_TRACE(std::to_string(before) + last + larger + " at " + std::to_string(scale8));
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, 80, HEIGHT);
    text.addAnnotatedParagraph({sizedRun(kana.c_str(), 8), sizedRun(larger.c_str(), scale8), sizedRun("いう", 8)});
    std::string shown;
    for (const auto& page : text.layoutPages()) {
      for (size_t i = 0; i < page.glyphs.size(); i++) {
        const VerticalGlyph& g = page.glyphs[i];
        if (g.codepoint != 0) {
          utf8AppendCodepoint(g.codepoint, shown);
        } else {
          shown += page.glyphText(g);
        }
        const bool isLarger = shown.size() > kana.size() && shown.size() <= kana.size() + larger.size();
        EXPECT_EQ(g.scale8, isLarger ? scale8 : 8);
        const int cell = 20 * g.scale8 / 8;
        const int mark = Kinsoku::verticalShiftType(g.codepoint);
        // The ink of a closing bracket is in the first half of its cell.
        if (mark != 1) EXPECT_LE(g.y + (mark == 2 ? cell / 2 : cell), HEIGHT + 1);
        if (g.codepoint == U'「') {
          ASSERT_LT(i + 1, page.glyphs.size());
          EXPECT_EQ(page.glyphs[i + 1].column, g.column);
        }
        if (i == 0 || page.glyphs[i - 1].column != g.column) continue;
        // Two marks close up: MarksOfTwoSizesDoNotOverlap checks them.
        if (mark == 0 || Kinsoku::verticalShiftType(page.glyphs[i - 1].codepoint) == 0) {
          EXPECT_GT(g.y, page.glyphs[i - 1].y);
        }
      }
    }
    EXPECT_EQ(shown, kana + larger + "いう");
  };
  for (const char* larger : {"大", "大きい", "1", "12", "!?", "ー", "っ", "。", "」"}) {
    for (const char* last : {"あ", "「", "。"}) {
      // An empty pair of brackets is no text.
      if (std::string(last) == "「" && (std::string(larger) == "」" || std::string(larger) == "。")) continue;
      for (uint8_t scale8 = 9; scale8 <= 24; scale8++) {
        for (int before = 0; before <= 81; before++) check(before, last, larger, scale8);
      }
    }
  }
}

// Smaller text that may not start a column follows the larger character that ends the one before, below its cell.
TEST(VerticalSizedRuns, ASmallStopHangsBelowALargerCharacter) {
  const auto pages = layoutSized({sizedRun("あいうえおかきく", 8), sizedRun("大", 16), sizedRun("。さし", 8)}, 200);
  ASSERT_EQ(pages.size(), 1u);
  const VerticalGlyph* large = firstGlyphOf(pages[0], U'大');
  const VerticalGlyph* stop = firstGlyphOf(pages[0], U'。');
  ASSERT_NE(large, nullptr);
  ASSERT_NE(stop, nullptr);
  EXPECT_EQ(stop->column, large->column);
  EXPECT_GE(stop->y, large->y + 36);  // the ink of 大 ends 4px above its cell's end
}

TEST(VerticalSizedRuns, ACharacterPulledBackOverThePageBreakKeepsItsStyle) {
  // The large え leaves room for a small っ below it, but the text at its size has already gone on: to the next
  // column on a wide page, to the next page on one of five columns.
  std::vector<VerticalParsedText::RubyRun> runs(3);
  runs[0].baseText = fullPage("あいうえおかきく");
  runs[1].baseText = "え";
  runs[1].scale8 = 12;
  runs[2].baseText = "っと";
  runs[2].scale8 = 4;
  runs[2].style = EpdFontFamily::BOLD;
  runs[2].emphasis = true;
  const auto pulledBack = [&](const uint16_t width) {
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, width, VIEWPORT_H);
    text.addAnnotatedParagraph(runs);
    const auto pages = text.layoutPages();
    const VerticalGlyph* small = firstGlyphOf(pages[0], U'っ');
    return small ? *small : VerticalGlyph{};
  };
  constexpr uint16_t FIVE_COLUMNS = 110;  // four of 20 px and one of 30
  const VerticalGlyph overPage = pulledBack(FIVE_COLUMNS);
  const VerticalGlyph overColumn = pulledBack(FIVE_COLUMNS + 20);
  ASSERT_EQ(overPage.codepoint, static_cast<uint32_t>(U'っ'));
  ASSERT_EQ(overColumn.codepoint, static_cast<uint32_t>(U'っ'));
  EXPECT_EQ(overPage.column, 4);
  EXPECT_EQ(overPage.style, static_cast<uint32_t>(EpdFontFamily::BOLD));
  EXPECT_EQ(overPage.emphasis, 1u);
  EXPECT_EQ(overPage.x + 20, overColumn.x);
  EXPECT_EQ(overPage.y, overColumn.y);
}

TEST(VerticalPageBreak, TextAfterAnEllipsisIsMeasuredInItsOwnFont) {
  const uint16_t family = 9;
  const int font = GfxRenderer::HIGH_INK_FONT;
  bookfonts::setFamilies(&family, &font, 1);
  const auto gapAfterDots = [](const std::vector<VerticalParsedText::RubyRun>& runs) {
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, VIEWPORT_W, VIEWPORT_H);
    text.addAnnotatedParagraph(runs);
    const auto pages = text.layoutPages();
    const auto& glyphs = pages.back().glyphs;
    return glyphs.back().y - glyphs[glyphs.size() - 2].y;
  };
  VerticalParsedText::RubyRun readerFont, bookFont;
  readerFont.baseText = "…漢";
  bookFont.baseText = "…漢";
  bookFont.fontSlot = bookfonts::slotForFamily(family);
  const int alone = gapAfterDots({bookFont});
  EXPECT_GT(alone, gapAfterDots({readerFont}));
  EXPECT_EQ(gapAfterDots({readerFont, bookFont}), alone);
  bookfonts::clear();
}

TEST(BookFontMap, TheGothicFontServesSansFamiliesTheBookDoesNotShip) {
  const uint16_t shipped = fontFamilyKeyOf("Shipped");
  const int publisher = 1234;
  const int gothic = 5678;
  const uint16_t sansJa = fontFamilyListKey("sans-serif-ja, sans-serif");
  EXPECT_EQ(bookfonts::slotForFamily(sansJa), 0);  // nothing loaded: the property changes nothing

  bookfonts::setSansFont(gothic);
  EXPECT_EQ(bookfonts::fontIdForFamily(sansJa), gothic);
  EXPECT_EQ(bookfonts::fontIdForFamily(fontFamilyListKey("sans-serif")), gothic);
  EXPECT_EQ(bookfonts::fontIdForFamily(fontFamilyListKey("serif-ja, serif")), 0);
  EXPECT_EQ(bookfonts::fontIdForFamily(0), 0);
  EXPECT_EQ(bookfonts::slotForFamily(fontFamilyListKey("serif-ja, serif")), bookfonts::READER_SLOT);
  EXPECT_EQ(bookfonts::fontIdForSlot(bookfonts::slotForFontId(gothic)), gothic);
  EXPECT_TRUE(bookfonts::isBookFont(gothic));
  EXPECT_FALSE(bookfonts::isBookFont(0));

  // The book's own font wins, also for a list that falls back to sans-serif.
  bookfonts::setFamilies(&shipped, &publisher, 1);
  EXPECT_EQ(bookfonts::fontIdForFamily(fontFamilyListKey("Shipped, sans-serif")), publisher);
  EXPECT_EQ(bookfonts::fontIdForFamily(sansJa), gothic);

  bookfonts::clear();
  EXPECT_EQ(bookfonts::fontIdForFamily(sansJa), gothic);  // publisher fonts only
  bookfonts::setSansFont(0);
  EXPECT_EQ(bookfonts::slotForFamily(sansJa), 0);
}

// A <br> after the last character that fits a page, before one that may not start a column, and a Latin word or a
// number later on. The layout ran forever: it runs in a process of its own that an alarm ends.
TEST(VerticalPageBreakDeathTest, ABreakAtTheEndOfAPageEndsTheLayout) {
  const auto layoutAll = [] {
    alarm(10);
    for (const char* mark : {"。", "」", "ー", "っ", "？"}) {
      for (const char* later : {"word", "1234", "12", "!?"}) {
        for (int before = 1; before <= 51; before++) {
          std::string kana;
          for (int i = 0; i < before; i++) kana += "あ";
          const std::string text = kana + "\v" + mark + "い\v" + later + "う";
          std::string shown;
          size_t headColumns = 0;
          for (const auto& page : layoutRuns({linkRun(text.c_str(), 0)})) {
            for (size_t i = 0; i < page.glyphs.size(); i++) {
              const VerticalGlyph& g = page.glyphs[i];
              const bool opensColumn = i == 0 || page.glyphs[i - 1].column != g.column;
              if (opensColumn && shown == kana) headColumns++;
              if (g.codepoint != 0) {
                utf8AppendCodepoint(g.codepoint, shown);
              } else {
                shown += page.glyphText(g);
              }
            }
          }
          if (shown != kana + mark + "い" + later + "う" || headColumns != 1) _exit(1);
        }
      }
    }
    _exit(0);
  };
  EXPECT_EXIT(layoutAll(), testing::ExitedWithCode(0), "");
}

// A mark after a sideways word or number that ends at the foot: 。 hangs right below the word, any other goes to the
// next column with it. Neither is drawn over the word.
void expectMarksClearOfWords() {
  for (const char* word : {"abc", "abcdef", "of", "a", "two words", "1234"}) {
    for (const char* mark : {"。", "」", "ー", "っ", "？"}) {
      // Marks and words above it slide the column up.
      for (const char* before : {"あ", "、", "ab", "。「"}) {
        for (int count = 1; count <= 41; count++) {
          for (const uint8_t scale8 : {8, 12}) {
            std::string kana;
            for (int i = 0; i < count; i++) kana += i % 4 == 3 ? before : "あ";
            SCOPED_TRACE(kana + word + mark + std::to_string(scale8));
            GfxRenderer renderer;
            VerticalParsedText text(renderer, 0, 60, VIEWPORT_H);
            text.addAnnotatedParagraph(
                {sizedRun(kana.c_str(), 8), sizedRun(word, scale8), sizedRun(mark, 8), sizedRun("いう", 8)});
            std::string shown;
            for (const auto& page : text.layoutPages()) {
              const auto ink = inkSpans(page);
              for (size_t i = 0; i < ink.size(); i++) {
                const VerticalGlyph& g = page.glyphs[i];
                if (g.codepoint != 0) {
                  utf8AppendCodepoint(g.codepoint, shown);
                } else {
                  for (const char* c = page.glyphText(g); *c != 0; c++) {
                    if (*c != ' ') shown += *c;
                  }
                }
                if ((g.codepoint == U'。' || g.codepoint == U'」') && shown.size() > kana.size()) {
                  EXPECT_TRUE(i > 0 && ink[i].column == ink[i - 1].column) << mark << " starts a column";
                }
                const bool afterRun = i > 0 && page.glyphs[i - 1].renderKind == VerticalGlyph::RotatedRun;
                if (afterRun && ink[i].column == ink[i - 1].column) {
                  EXPECT_GE(ink[i].top, ink[i - 1].bottom - 1);
                  if (g.codepoint == U'。') EXPECT_LE(ink[i].top, VIEWPORT_H + 2);
                }
              }
            }
            std::string expected = kana + word + mark + "いう";
            std::erase(expected, ' ');
            EXPECT_EQ(shown, expected);
          }
        }
      }
    }
  }
}

TEST(VerticalSizedRuns, AMarkAfterAWordAtTheFootStaysClearOfIt) {
  // With narrow letters a short word takes one row only.
  for (const int advance : {20, 10, 7}) {
    GfxRenderer::latinAdvance = advance;
    SCOPED_TRACE("letters of " + std::to_string(advance));
    expectMarksClearOfWords();
  }
  GfxRenderer::latinAdvance = GfxRenderer::EM;
}

// A phrase longer than one run is cut at a space, whatever the column's length. A link in its second part marks no
// text before it.
TEST(VerticalSizedRuns, ALongPhraseIsCutBetweenWords) {
  const std::string phrase = "the quick brown fox jumps over the lazy dog and runs away from here to there again";
  for (size_t skip = 0; skip < 20; skip++) {
    for (const uint16_t height : {400, 2400}) {
      SCOPED_TRACE(std::to_string(skip) + " " + std::to_string(height));
      const std::string text = phrase.substr(skip);
      auto link = linkRun("next", 5);
      const auto pages = [&] {
        GfxRenderer renderer;
        VerticalParsedText layoutText(renderer, 0, 400, height);
        layoutText.addAnnotatedParagraph({linkRun("あ", 0), linkRun((text + " ").c_str(), 0), link, linkRun("い", 0)});
        return layoutText.layoutPages();
      }();
      std::string shown;
      for (const auto& page : pages) {
        for (const auto& g : page.glyphs) {
          if (g.codepoint != 0) continue;
          const std::string part = page.glyphText(g);
          EXPECT_LE(part.size(), 65u);
          shown += (shown.empty() ? "" : " ") + part;
          if (part.find("next") == std::string::npos) EXPECT_TRUE(g.linkId == 0 || height == 400) << part;
        }
      }
      EXPECT_EQ(shown, (text[0] == ' ' ? text.substr(1) : text) + " next");
    }
  }
}

// Two marks of different sizes close up by the white half of the one that has it. The ink of a closing mark is in the
// first half of its cell, that of an opening bracket in the second.
TEST(VerticalSizedRuns, MarksOfTwoSizesDoNotOverlap) {
  constexpr char32_t OPENING = U'「';
  for (const char* first : {"。", "」", "「"}) {
    for (const char* second : {"。", "」", "「"}) {
      for (const auto& [firstScale, secondScale] : {std::pair<uint8_t, uint8_t>{8, 16}, {16, 8}, {8, 12}, {8, 8}}) {
        SCOPED_TRACE(std::string(first) + second + std::to_string(firstScale) + "/" + std::to_string(secondScale));
        const auto pages =
            layoutSized({sizedRun("あ", 8), sizedRun(first, firstScale), sizedRun(second, secondScale)}, 400);
        ASSERT_EQ(pages.size(), 1u);
        ASSERT_EQ(pages[0].glyphs.size(), 3u);
        const VerticalGlyph& a = pages[0].glyphs[1];
        const VerticalGlyph& b = pages[0].glyphs[2];
        // The fixture's 。 is 16px high and starts up to 2px above its cell.
        const int aEnd = a.y + (a.codepoint == OPENING ? 20 : 10) * a.scale8 / 8;
        const int bStart = b.y + (b.codepoint == OPENING ? 10 : 0) * b.scale8 / 8;
        EXPECT_GE(bStart, aEnd - 5);
      }
    }
  }
}

// The space that marks give up moves the rest of their own column only, not the next page's on a page of one column.
TEST(VerticalPageBreak, AColumnsSlideEndsWithItsPage) {
  int secondPages = 0;
  for (int before = 0; before <= 8; before++) {
    std::string paragraph;
    for (int i = 0; i < before; i++) paragraph += "あ";
    paragraph += "。「い」。「";
    for (int i = 0; i < 25; i++) paragraph += "う";
    SCOPED_TRACE(before);
    GfxRenderer renderer;
    VerticalParsedText text(renderer, 0, 20, VIEWPORT_H);
    text.addParagraph(paragraph);
    for (const auto& page : text.layoutPages()) {
      if (std::any_of(page.glyphs.begin(), page.glyphs.end(), [](const auto& g) { return g.codepoint != U'う'; })) {
        continue;
      }
      secondPages++;
      for (size_t i = 0; i < page.glyphs.size(); i++) EXPECT_EQ(page.glyphs[i].y, 20 * i) << "glyph " << i;
    }
  }
  EXPECT_GE(secondPages, 9);
}

// A word or number longer than its column runs past the foot. The mark after it starts the next column or page, not on
// the word and not below it.
TEST(VerticalSizedRuns, AMarkAfterAWordLongerThanTheColumnStaysOffIt) {
  for (const char* word : {"incomprehensible", "abcdefghijk", "1234567890123456", "12345678901"}) {
    for (const char* mark : {"。", "、", "」", "ー"}) {
      for (const uint16_t width : {400, 20}) {
        SCOPED_TRACE(std::string(word) + mark + std::to_string(width));
        GfxRenderer renderer;
        VerticalParsedText text(renderer, 0, width, VIEWPORT_H);
        text.addAnnotatedParagraph({sizedRun(word, 8), sizedRun(mark, 8), sizedRun("いう", 8)});
        std::string shown;
        for (const auto& page : text.layoutPages()) {
          for (size_t i = 0; i < page.glyphs.size(); i++) {
            const VerticalGlyph& g = page.glyphs[i];
            if (g.codepoint == 0) {
              if (i + 1 < page.glyphs.size()) EXPECT_NE(page.glyphs[i + 1].column, g.column);
            } else {
              EXPECT_LT(g.y, VIEWPORT_H);
              utf8AppendCodepoint(g.codepoint, shown);
            }
          }
        }
        EXPECT_EQ(shown, std::string(mark) + "いう");
      }
    }
  }
}

// A 。 after a group with long furigana stays in its column, below the last character of the group, also when words
// above it have slid the column up and at the end of a page.
TEST(VerticalPageBreak, AStopAfterARubyGroupStaysInItsColumn) {
  for (const char* reading : {"かんじ", "かんじよ", "かんじよみ", "かんじよみかた", "かんじよみかたな"}) {
    for (const char* head : {"", "あ、い、う", "あ ab い cd う"}) {
      for (int before = 0; before <= 62; before++) {
        std::string start = head;
        for (int i = 0; i < before; i++) start += "え";
        SCOPED_TRACE(start + reading);
        auto ruby = sizedRun("漢字", 8);
        ruby.rubyText = reading;
        GfxRenderer renderer;
        VerticalParsedText text(renderer, 0, 60, VIEWPORT_H);
        text.setRubyShown(true);
        text.addAnnotatedParagraph({sizedRun(start.c_str(), 8), ruby, sizedRun("。おか", 8)});
        for (const auto& page : text.layoutPages()) {
          const auto ink = inkSpans(page);
          for (size_t i = 0; i < ink.size(); i++) {
            if (page.glyphs[i].codepoint != U'。') continue;
            ASSERT_GT(i, 0u);
            EXPECT_EQ(ink[i].column, ink[i - 1].column);
            // The ink of 。 may start up to 2px above its cell, that of 字 ends 2px before its own.
            EXPECT_GE(ink[i].top, ink[i - 1].bottom);
          }
        }
      }
    }
  }
}

// A word whose last letter is in a piece of its own (<b>s</b>) stays whole when a mark after it goes to the next
// column.
TEST(VerticalSizedRuns, AMarkNeverTakesAWordsPlace) {
  for (const char* mark : {"」", "ー", "っ", "。"}) {
    for (int before = 0; before <= 22; before++) {
      for (const char* word : {"abc", "o", "wonderful", "incomprehensible"}) {
        std::string kana;
        for (int i = 0; i < before; i++) kana += "あ";
        for (const uint16_t width : {400, 20}) {
          GfxRenderer renderer;
          VerticalParsedText text(renderer, 0, width, VIEWPORT_H);
          text.addAnnotatedParagraph(
              {sizedRun(kana.c_str(), 8), sizedRun(word, 8), sizedRun("s", 8), sizedRun(mark, 8), sizedRun("い", 8)});
          std::string shown;
          for (const auto& page : text.layoutPages()) {
            for (const auto& g : page.glyphs) {
              if (g.codepoint != 0) {
                utf8AppendCodepoint(g.codepoint, shown);
              } else {
                shown += page.glyphText(g);
              }
            }
          }
          EXPECT_EQ(shown, kana + word + "s" + mark + "い");
        }
      }
    }
  }
}

// A long number at the start of an indented block stays in the block's first column: the next one has no more room.
TEST(VerticalPageBreak, ALongNumberLeavesNoBlankColumnInABlock) {
  VerticalBlockParams params;
  params.startEm = 3;
  for (const char* number : {"1234567」", "12345678", "123456789012"}) {
    const auto pages = layoutOneBlock(params, number);
    ASSERT_EQ(pages.size(), 1u);
    ASSERT_FALSE(pages[0].glyphs.empty());
    EXPECT_EQ(pages[0].glyphs[0].column, 0) << number;
  }
}

TEST(VerticalPageBreak, ASpaceBeforeANumberDoesNotTurnItSideways) {
  const auto numbersIn = [](const std::string& text) {
    std::vector<std::pair<std::string, VerticalGlyph::RenderKind>> out;
    for (const auto& page : layout({text})) {
      for (const auto& g : page.glyphs) {
        const std::string number(page.glyphText(g));
        if (!number.empty()) out.emplace_back(number, static_cast<VerticalGlyph::RenderKind>(g.renderKind));
      }
    }
    return out;
  };
  using Numbers = std::vector<std::pair<std::string, VerticalGlyph::RenderKind>>;
  const Numbers date = {{"11", VerticalGlyph::UprightRun}, {"28", VerticalGlyph::UprightRun}};
  EXPECT_EQ(numbersIn("２０１２／11／28"), date);
  EXPECT_EQ(numbersIn("２０１２／ 11／28"), date);
  EXPECT_EQ(numbersIn("２０１２／ 11 ／ 28 "), date);
  EXPECT_EQ(numbersIn("第11 28日"), date);
  EXPECT_EQ(numbersIn("第 28日"), (Numbers{{"28", VerticalGlyph::UprightRun}}));
  // A number that belongs to a word stays with it.
  EXPECT_EQ(numbersIn("第 11 km"), (Numbers{{"11 km", VerticalGlyph::RotatedRun}}));
  EXPECT_EQ(numbersIn("第Part 11"), (Numbers{{"Part 11", VerticalGlyph::RotatedRun}}));
  EXPECT_EQ(numbersIn("第 1938 年"), (Numbers{{"1938", VerticalGlyph::RotatedRun}}));
}

// A 。 after an upright digit or pair that fills the page hangs below it, as after any other character.
TEST(VerticalPageBreak, AStopAfterAnUprightNumberStaysOnItsPage) {
  for (const char* last : {"1", "12", "!?", "あ", "漢"}) {
    for (int before = 0; before <= 52; before++) {
      std::string kana;
      for (int i = 0; i < before; i++) kana += "あ";
      SCOPED_TRACE(kana + last);
      std::string shown;
      for (const auto& page : layout({kana + last + "。いう"})) {
        ASSERT_FALSE(page.glyphs.empty());
        EXPECT_NE(page.glyphs[0].codepoint, U'。');
        for (const auto& g : page.glyphs) {
          if (g.codepoint != 0) {
            utf8AppendCodepoint(g.codepoint, shown);
          } else {
            shown += page.glyphText(g);
          }
        }
      }
      EXPECT_EQ(shown, kana + last + "。いう");
    }
  }
}

// Only a word longer than the column runs past the foot. The words after it are all on the page.
TEST(VerticalSizedRuns, WordsAfterAWordLongerThanTheColumnGoOn) {
  for (const uint16_t width : {400, 20}) {
    const auto pages = [&] {
      GfxRenderer renderer;
      VerticalParsedText text(renderer, 0, width, VIEWPORT_H);
      text.addAnnotatedParagraph({sizedRun("あ incomprehensible words incomprehensible to all。い", 8)});
      return text.layoutPages();
    }();
    std::string shown;
    for (const auto& page : pages) {
      const auto ink = inkSpans(page);
      for (size_t i = 0; i < ink.size(); i++) {
        const VerticalGlyph& g = page.glyphs[i];
        if (g.codepoint != 0) continue;
        shown += std::string(page.glyphText(g)) + "|";
        if (std::string(page.glyphText(g)) != "incomprehensible") EXPECT_LE(ink[i].bottom, VIEWPORT_H);
      }
    }
    EXPECT_EQ(shown, "incomprehensible|words|incomprehensible|to all|");
  }
}

TEST(VerticalGuidelines, StandBesideEachColumnOfTextOverItsFullHeight) {
  const auto pages = layout({std::string(TEN) + "短い。", "今"});
  ASSERT_EQ(pages.size(), 1u);
  const VerticalGuidelines lines(pages[0], 20, 0);
  EXPECT_EQ(lines.bodyColumns, 0b111u);
  EXPECT_EQ(lines.heightPx, 200);
  for (size_t column = 0; column < 3; ++column) {
    EXPECT_EQ(lines.textLeft[column], 80 - static_cast<int>(column) * 20) << column;
    EXPECT_EQ(lines.lineX(column), lines.textLeft[column] - 2);
  }
  // With space between the characters: ten cells and nine gaps.
  EXPECT_EQ(VerticalGuidelines(pages[0], 20, 3).heightPx, 227);
}

TEST(VerticalGuidelines, LeaveOutHeadingsImagesAndBlankColumns) {
  VerticalPage page;
  page.rowsPerColumn = 10;
  const auto add = [&page](const uint32_t cp, const uint8_t column, const uint16_t x, const uint8_t scale8) {
    VerticalGlyph g;
    g.codepoint = cp;
    g.column = column;
    g.x = x;
    g.scale8 = scale8;
    page.glyphs.push_back(g);
  };
  add(U'題', 0, 200, 12);
  add(VerticalParsedText::IMAGE_MARKER_BASE, 1, 180, 8);
  add(0x3000, 2, 160, 8);
  add(U'小', 3, 145, 4);   // half size, alone: the column is as narrow as it
  add(U'大', 4, 110, 12);  // an enlarged character among body text
  add(U'字', 4, 115, 8);
  add(0x3000, 5, 90, 8);  // a body-size blank keeps the column 20 px wide: 5 px on each side of the half-size text
  add(U'小', 5, 95, 4);
  const VerticalGuidelines lines(page, 20, 0);
  EXPECT_EQ(lines.bodyColumns, 0b111000u);
  EXPECT_EQ(lines.textLeft[3], 145);
  EXPECT_EQ(lines.textLeft[5], 90);
  EXPECT_EQ(lines.textLeft[4], 110);

  page.imagePath = "/image.bmp";
  EXPECT_EQ(VerticalGuidelines(page, 20, 0).bodyColumns, 0u);
}
