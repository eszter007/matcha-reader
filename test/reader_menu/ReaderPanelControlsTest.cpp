#include <gtest/gtest.h>

#include <vector>

#include "ReaderPanelControls.h"

using namespace panelcontrols;

namespace {
using Settings = CrossPointSettings;

std::vector<Control> controlsOf(const Panel panel, const Book& book) {
  Control out[kMaxControls];
  const int count = list(panel, book, out);
  return {out, out + count};
}
}  // namespace

TEST(ReaderPanelControls, ABookShowsOnlyTheControlsItCanUse) {
  const Book latin;
  EXPECT_EQ(controlsOf(Panel::Text, latin),
            (std::vector{Control::Size, Control::Font, Control::FocusReading, Control::MoreSettings}));
  EXPECT_EQ(controlsOf(Panel::Page, latin),
            (std::vector{Control::LineSpacing, Control::Margins, Control::Alignment, Control::Orientation}));

  Book japanese{.cjk = true, .canBeVertical = true, .furigana = true};
  EXPECT_EQ(controlsOf(Panel::Text, japanese), (std::vector{Control::Size, Control::Font, Control::Furigana,
                                                            Control::FuriganaSize, Control::MoreSettings}));
  EXPECT_EQ(controlsOf(Panel::Page, japanese),
            (std::vector{Control::LineSpacing, Control::Margins, Control::Orientation, Control::Writing}));
  japanese.furigana = false;
  EXPECT_EQ(controlsOf(Panel::Text, japanese),
            (std::vector{Control::Size, Control::Font, Control::Furigana, Control::MoreSettings}));

  // A book without a CJK language tag that the reader turned vertical.
  const Book forced{.canBeVertical = true};
  EXPECT_EQ(controlsOf(Panel::Text, forced), (std::vector{Control::Size, Control::Font, Control::Furigana,
                                                          Control::FocusReading, Control::MoreSettings}));
  EXPECT_EQ(controlsOf(Panel::Page, forced), (std::vector{Control::LineSpacing, Control::Margins, Control::Alignment,
                                                          Control::Orientation, Control::Writing}));
}

TEST(ReaderPanelControls, AValueBetweenTwoPicturesLightsTheNearest) {
  EXPECT_EQ(nearestPick(kMarginPicks, 20), 1);
  EXPECT_EQ(nearestPick(kMarginPicks, 25), 2);
  EXPECT_EQ(nearestPick(kMarginPicks, 40), 2);
  EXPECT_EQ(nearestPick(kSpacingPicks, 3), 1);
}

TEST(ReaderPanelControls, ATapPicksAPictureAStepGoesThroughEveryValue) {
  EXPECT_EQ(changedLineSpacing(3, 0, 0), Settings::LINE_SPACING_100);
  EXPECT_EQ(changedLineSpacing(3, -1, 1), 4);
  EXPECT_EQ(changedLineSpacing(Settings::LINE_COMPRESSION_COUNT - 1, -1, 1), Settings::LINE_COMPRESSION_COUNT - 1);
  EXPECT_EQ(changedMargin(10, 2, 0), 30);
  EXPECT_EQ(changedMargin(10, -1, 1), 15);
  EXPECT_EQ(changedMargin(Settings::SCREEN_MARGIN_MAX, -1, 1), Settings::SCREEN_MARGIN_MAX);
  EXPECT_EQ(changedAlignment(3, -1, 1), 0);
  // The book's own style has no picture: a step from it starts at the first one.
  EXPECT_EQ(changedAlignment(4, -1, 1), 1);
  EXPECT_EQ(changedOrientation(0, -1, -1), 3);
}

TEST(ReaderPageDraft, StepsFromPictureToPictureAndStopsAtTheEnds) {
  PageDraft draft;
  draft.start({.fontPointSize = 14, .lineSpacing = 3, .screenMargin = 20, .orientation = 3});
  draft.step(Control::LineSpacing, 1);
  EXPECT_EQ(draft.values().lineSpacing, Settings::LINE_SPACING_145);
  draft.step(Control::Margins, 1);
  draft.step(Control::Margins, 1);
  EXPECT_EQ(draft.values().screenMargin, 30);
  draft.step(Control::Orientation, 1);
  EXPECT_EQ(draft.values().orientation, 0);
  draft.step(Control::Writing, -1);
  EXPECT_TRUE(draft.values().vertical);
  draft.step(Control::Writing, -1);
  EXPECT_FALSE(draft.values().vertical);
  EXPECT_EQ(draft.values().fontPointSize, 14);
}

TEST(ReaderPageDraft, IsAppliedOnceAndADroppedOneNever) {
  PageDraft draft;
  EXPECT_FALSE(draft.active());
  draft.start({.fontPointSize = 14});
  draft.setPointSize(16);
  EXPECT_TRUE(draft.active());
  EXPECT_EQ(draft.take().fontPointSize, 16);
  EXPECT_FALSE(draft.active());
  draft.start({.fontPointSize = 12});
  EXPECT_EQ(draft.values().fontPointSize, 12);
  draft.drop();
  EXPECT_FALSE(draft.active());
}
