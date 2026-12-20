#pragma once

#include <algorithm>

// What is selected in the toolbar reader menu: the control on the toolbar, the open panel's tool, the row
// in it, and whether the button cursor is drawn. Not synchronized: only the loop task moves it, and whoever
// draws the menu reads it.
class ReaderMenuCursor {
 public:
  static constexpr int kToolCount = 5;  // Contents, Text, Page, Translate, More
  static constexpr int kTranslateTool = 3;
  // The toolbar's controls: the chapter steps, the bookmark, then the tools.
  static constexpr int kPrevChapter = 0;
  static constexpr int kNextChapter = 1;
  static constexpr int kBookmark = 2;
  static constexpr int kFirstTool = 3;
  static constexpr int kControlCount = kFirstTool + kToolCount;
  // Rows a held Up or Down button jumps.
  static constexpr int kHoldRows = 10;

  // `shown`: draw the cursor from the start. Touch boards wait until a button moves it, so a tapped row
  // is not left inverted.
  void openToolbar(const bool shown) {
    openTool_ = 0;
    control_ = kFirstTool;
    open(shown);
  }
  // Call setOpenTool() first: the tool row and leavePanel() go to that tool.
  void openPanel(const int row, const bool shown) {
    row_ = row;
    open(shown);
  }
  // The toolbar again after a screen opened from it: the control picked there stays.
  void reopenToolbar(const bool shown) {
    openTool_ = 0;
    holdJumped_ = false;
    shown_ = shown;
  }
  // From a panel up to the toolbar, onto the panel's tool.
  void leavePanel() {
    onToolRow_ = false;
    control_ = kFirstTool + openTool_;
  }

  // Whether the Translate tool is there: a Gemini key is set.
  void setTranslateShown(const bool shown) { translateShown_ = shown; }
  bool translateShown() const { return translateShown_; }

  int openTool() const { return openTool_; }
  void setOpenTool(const int tool) { openTool_ = tool; }
  // The next or previous tool that has a panel; Translate is an action.
  int neighbourPanelTool(const bool next) const {
    int tool = openTool_;
    do {
      tool = stepped(tool, next, kToolCount);
    } while (tool == kTranslateTool);
    return tool;
  }

  // The toolbar control under the cursor. On a panel's tool row it is always a tool.
  int control() const { return control_; }
  int controlTool() const { return control_ - kFirstTool; }
  void setControlTool(const int tool) { control_ = kFirstTool + tool; }
  void stepControl(const bool next) {
    do {
      control_ = stepped(control_, next, kControlCount);
    } while (control_ >= kFirstTool && !toolShown(controlTool()));
    shown_ = true;
  }

  // The tool row below a panel's rows.
  bool onToolRow() const { return onToolRow_; }
  void leaveToolRow() { onToolRow_ = false; }
  void stepTool(const bool next) {
    int tool = controlTool();
    do {
      tool = stepped(tool, next, kToolCount);
    } while (!toolShown(tool));
    setControlTool(tool);
  }

  int row() const { return row_; }
  void setRow(const int row) { row_ = row; }
  // Rows dropped out of the panel: the cursor goes to the last one left.
  void keepRowBelow(const int rowCount) { row_ = std::max(0, std::min(row_, rowCount - 1)); }
  // One row up or down; past either end to the tool row.
  void stepRow(const bool up, const bool down, const int rowCount) {
    shown_ = true;
    if ((down && row_ >= rowCount - 1) || (up && row_ <= 0)) {
      onToolRow_ = true;
      setControlTool(openTool_);
    } else {
      row_ += up ? -1 : 1;
    }
  }
  void scrollRows(const int delta, const int rowCount) { row_ = std::clamp(row_ + delta, 0, rowCount - 1); }
  // A hold jumps once, until the button is released.
  bool holdJumped() const { return holdJumped_; }
  void holdReleased() { holdJumped_ = false; }
  void holdJump(const bool down, const int rowCount) {
    scrollRows(down ? kHoldRows : -kHoldRows, rowCount);
    holdJumped_ = true;
    shown_ = true;
  }

  bool shown() const { return shown_; }
  void show() { shown_ = true; }
  void hide() { shown_ = false; }
  // What to draw; -1 for no cursor there.
  int drawnControl(const bool toolbarOpen) const { return (toolbarOpen || onToolRow_) && shown_ ? control_ : -1; }
  int drawnRow() const { return shown_ && !onToolRow_ ? row_ : -1; }

 private:
  void open(const bool shown) {
    shown_ = shown;
    onToolRow_ = false;
    holdJumped_ = false;
  }
  bool toolShown(const int tool) const { return tool != kTranslateTool || translateShown_; }
  static int stepped(const int value, const bool next, const int count) {
    return (value + (next ? 1 : count - 1)) % count;
  }

  int openTool_ = 0;
  int control_ = kFirstTool;
  int row_ = 0;
  bool translateShown_ = false;
  bool holdJumped_ = false;
  bool shown_ = false;
  bool onToolRow_ = false;
};
