#include <ReaderPanelState.h>
#include <gtest/gtest.h>

namespace {
using Panel = ReaderPanelState::Panel;
using Owed = ReaderPanelState::Owed;

// Opens `panel` the way the reader does. True when the page was bare.
bool open(ReaderPanelState& state, const Panel panel) {
  const bool bare = state.beginOpen();
  state.show(panel);
  state.endOpen();
  return bare;
}

TEST(ReaderPanelState, StartsClosed) {
  const ReaderPanelState state;
  EXPECT_FALSE(state.isOpen());
  EXPECT_FALSE(state.takesInput());
  EXPECT_FALSE(state.drawn());
  EXPECT_FALSE(state.closeRendered());
}

TEST(ReaderPanelState, IsNotDrawnBeforeItsSetupIsDone) {
  ReaderPanelState state;
  EXPECT_TRUE(state.beginOpen());
  state.show(Panel::Toolbar);
  EXPECT_FALSE(state.drawn());
  state.endOpen();
  EXPECT_TRUE(state.drawn());
  EXPECT_TRUE(state.takesInput());
}

TEST(ReaderPanelState, OnlyTheFirstPanelOpensOverABarePage) {
  ReaderPanelState state;
  EXPECT_TRUE(open(state, Panel::Toolbar));
  EXPECT_FALSE(open(state, Panel::Text));
  EXPECT_EQ(state.panel(), Panel::Text);
}

TEST(ReaderPanelState, AFailedOpenLeavesNothingOpen) {
  ReaderPanelState state;
  state.beginOpen();
  state.endOpen();
  EXPECT_FALSE(state.isOpen());
  EXPECT_TRUE(open(state, Panel::Toolbar));
}

TEST(ReaderPanelState, AnOwedPaintIsTakenOnce) {
  ReaderPanelState state;
  open(state, Panel::Toolbar);
  state.owePaint(true);
  EXPECT_EQ(state.takeOwed(), Owed::PaintFirst);
  EXPECT_EQ(state.takeOwed(), Owed::None);
  state.owePaint(false);
  state.dropOwed();
  EXPECT_EQ(state.takeOwed(), Owed::None);
}

TEST(ReaderPanelState, ARepaintDoesNotReplaceAnOwedFirstPaint) {
  ReaderPanelState state;
  state.owePaint(true);
  state.owePaint(false);
  EXPECT_EQ(state.takeOwed(), Owed::PaintFirst);
  state.owePaint(false);
  state.owePaint(true);
  EXPECT_EQ(state.takeOwed(), Owed::PaintFirst);
}

TEST(ReaderPanelState, AnOwedCloseStopsDrawingAndInputButKeepsThePanel) {
  ReaderPanelState state;
  open(state, Panel::Text);
  state.owePaint(false);
  state.oweClose();
  EXPECT_FALSE(state.drawn());
  EXPECT_FALSE(state.takesInput());
  EXPECT_TRUE(state.isOpen());
  EXPECT_FALSE(state.closeRendered());
  EXPECT_EQ(state.takeOwed(), Owed::Close);
  EXPECT_TRUE(state.closeRendered());
  state.close();
  EXPECT_FALSE(state.isOpen());
  EXPECT_FALSE(state.closeRendered());
}

TEST(ReaderPanelState, OpeningAgainCancelsAnOwedClose) {
  ReaderPanelState state;
  open(state, Panel::Toolbar);
  state.oweClose();
  EXPECT_FALSE(open(state, Panel::Toolbar));  // the old panel is still on screen
  EXPECT_EQ(state.takeOwed(), Owed::None);
  EXPECT_FALSE(state.closeRendered());
  EXPECT_TRUE(state.drawn());
}

TEST(ReaderPanelState, OpeningAgainAfterTheCloseWasRenderedIsAFirstOpen) {
  ReaderPanelState state;
  open(state, Panel::Toolbar);
  state.oweClose();
  state.takeOwed();
  EXPECT_TRUE(open(state, Panel::Toolbar));
  EXPECT_FALSE(state.closeRendered());
  EXPECT_TRUE(state.drawn());
}

// The menu comes back from another screen without beginOpen().
TEST(ReaderPanelState, APanelShownNowIsNotClosedByAnOlderClose) {
  for (const bool rendered : {false, true}) {
    ReaderPanelState state;
    open(state, Panel::Toolbar);
    state.oweClose();
    if (rendered) state.takeOwed();
    state.show(Panel::Toolbar);
    EXPECT_FALSE(state.closeRendered());
    EXPECT_EQ(state.takeOwed(), Owed::None);
    EXPECT_TRUE(state.takesInput());
  }
}

TEST(ReaderPanelState, ShowingAPanelKeepsAnOwedPaint) {
  ReaderPanelState state;
  open(state, Panel::Text);
  state.owePaint(true);
  state.show(Panel::Toolbar);
  EXPECT_EQ(state.takeOwed(), Owed::PaintFirst);
}

TEST(ReaderPanelState, OnlyInputDuringAnOwedCloseChangesThePage) {
  ReaderPanelState state;
  open(state, Panel::Toolbar);
  state.noteInput();
  EXPECT_FALSE(state.takePageChanged());
  state.oweClose();
  state.noteInput();
  EXPECT_TRUE(state.takePageChanged());
  EXPECT_FALSE(state.takePageChanged());
  state.noteInput();
  state.oweClose();  // a new close starts clean
  EXPECT_FALSE(state.takePageChanged());
}

}  // namespace
