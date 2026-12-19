#pragma once

#include "ReaderPanelControls.h"
#include "ReaderToolbarUi.h"

// The rows of the open Text or Page panel as ReaderToolbarUi draws them. A member of the reader, so the
// rows are not on the render task's stack. build() needs the render lock.
class ReaderControlRows {
 public:
  // The rows point at fontName: keep it until they are drawn.
  void build(panelcontrols::Panel panel, const panelcontrols::Book& book, const panelcontrols::PageValues& values,
             const char* fontName);
  const ReaderToolbarUi::TextRow* rows() const { return rows_; }
  int count() const { return count_; }

 private:
  ReaderToolbarUi::TextRow rows_[panelcontrols::kMaxControls];
  int count_ = 0;
  char sizeLabel_[8] = {};
  char furiganaSizeLabel_[8] = {};
};
