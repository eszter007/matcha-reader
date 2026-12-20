#include <gtest/gtest.h>

#include "ReaderMenuCursor.h"

using Cursor = ReaderMenuCursor;

namespace {
constexpr int kText = 1;
constexpr int kPage = 2;
constexpr int kMore = 4;

Cursor panelCursor(const int tool, const int row, const bool shown = true) {
  Cursor cursor;
  cursor.openToolbar(shown);
  cursor.setOpenTool(tool);
  cursor.openPanel(row, shown);
  return cursor;
}
}  // namespace

TEST(ReaderMenuCursor, TheToolbarStepsOverAHiddenTranslateTool) {
  Cursor cursor;
  cursor.openToolbar(true);
  cursor.setControlTool(kPage);
  cursor.stepControl(true);
  EXPECT_EQ(cursor.controlTool(), kMore);
  cursor.stepControl(true);
  EXPECT_EQ(cursor.control(), Cursor::kPrevChapter);
  cursor.stepControl(false);
  cursor.stepControl(false);
  EXPECT_EQ(cursor.controlTool(), kPage);

  cursor.setTranslateShown(true);
  cursor.stepControl(true);
  EXPECT_EQ(cursor.controlTool(), Cursor::kTranslateTool);
}

TEST(ReaderMenuCursor, PanelsNeverSwitchToTranslate) {
  Cursor cursor = panelCursor(kPage, 0);
  cursor.setTranslateShown(true);
  EXPECT_EQ(cursor.neighbourPanelTool(true), kMore);
  cursor.setOpenTool(kMore);
  EXPECT_EQ(cursor.neighbourPanelTool(false), kPage);
  EXPECT_EQ(cursor.neighbourPanelTool(true), 0);
}

TEST(ReaderMenuCursor, PastEitherEndOfTheRowsIsTheToolRow) {
  Cursor cursor = panelCursor(kText, 0);
  cursor.stepRow(false, true, 3);
  cursor.stepRow(false, true, 3);
  EXPECT_EQ(cursor.drawnRow(), 2);
  EXPECT_EQ(cursor.drawnControl(false), -1);
  cursor.stepRow(false, true, 3);
  EXPECT_TRUE(cursor.onToolRow());
  EXPECT_EQ(cursor.row(), 2);
  EXPECT_EQ(cursor.drawnRow(), -1);
  EXPECT_EQ(cursor.drawnControl(false), Cursor::kFirstTool + kText);

  cursor = panelCursor(kText, 0);
  cursor.stepRow(true, false, 3);
  EXPECT_TRUE(cursor.onToolRow());
}

TEST(ReaderMenuCursor, UpWinsWhenBothButtonsArePressedBetweenTheEnds) {
  Cursor cursor = panelCursor(kText, 1);
  cursor.stepRow(true, true, 3);
  EXPECT_EQ(cursor.row(), 0);
  EXPECT_FALSE(cursor.onToolRow());
  cursor.stepRow(true, true, 3);
  EXPECT_TRUE(cursor.onToolRow());
}

TEST(ReaderMenuCursor, TheToolRowDoesNotChangeTheOpenTool) {
  Cursor cursor = panelCursor(kText, 0);
  cursor.stepRow(true, false, 3);
  cursor.stepTool(false);
  cursor.stepTool(false);
  EXPECT_EQ(cursor.controlTool(), kMore);
  EXPECT_EQ(cursor.openTool(), kText);
  cursor.leavePanel();
  EXPECT_EQ(cursor.controlTool(), kText);
  EXPECT_FALSE(cursor.onToolRow());
}

TEST(ReaderMenuCursor, AHoldJumpsOnceAndStopsAtTheEnds) {
  Cursor cursor = panelCursor(0, 5);
  cursor.holdJump(true, 100);
  EXPECT_EQ(cursor.row(), 5 + Cursor::kHoldRows);
  EXPECT_TRUE(cursor.holdJumped());
  cursor.holdReleased();
  EXPECT_FALSE(cursor.holdJumped());
  cursor.holdJump(false, 100);
  cursor.holdJump(false, 100);
  EXPECT_EQ(cursor.row(), 0);
  cursor.holdJump(true, 4);
  EXPECT_EQ(cursor.row(), 3);
  cursor.openPanel(0, true);
  EXPECT_FALSE(cursor.holdJumped());
}

TEST(ReaderMenuCursor, ATouchBoardDrawsNoCursorUntilAButtonMovesIt) {
  Cursor cursor;
  cursor.openToolbar(false);
  EXPECT_EQ(cursor.drawnControl(true), -1);
  cursor.stepControl(true);
  EXPECT_EQ(cursor.drawnControl(true), Cursor::kFirstTool + kText);

  cursor = panelCursor(0, 4, false);
  EXPECT_EQ(cursor.drawnRow(), -1);
  cursor.stepRow(false, true, 9);
  EXPECT_EQ(cursor.drawnRow(), 5);
  cursor.hide();
  EXPECT_EQ(cursor.drawnRow(), -1);
}

TEST(ReaderMenuCursor, ReopeningTheToolbarKeepsTheControlOpeningItDoesNot) {
  Cursor cursor = panelCursor(kMore, 3);
  cursor.setControlTool(kMore);
  cursor.reopenToolbar(true);
  EXPECT_EQ(cursor.controlTool(), kMore);
  EXPECT_EQ(cursor.openTool(), 0);
  cursor.openToolbar(true);
  EXPECT_EQ(cursor.control(), Cursor::kFirstTool);
}

TEST(ReaderMenuCursor, RowsThatDropOutPullTheCursorToTheLastOneLeft) {
  Cursor cursor = panelCursor(0, 4);
  cursor.keepRowBelow(5);
  EXPECT_EQ(cursor.row(), 4);
  cursor.keepRowBelow(3);
  EXPECT_EQ(cursor.row(), 2);
  cursor.keepRowBelow(0);
  EXPECT_EQ(cursor.row(), 0);
}
