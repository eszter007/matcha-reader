#include "ReaderControlRows.h"

#include <Epub/RubySize.h>
#include <I18n.h>

#include <cstdio>
#include <iterator>

static_assert(std::size(panelcontrols::kSpacingPicks) < ReaderToolbarUi::kOptionStride &&
                  CrossPointSettings::ORIENTATION_COUNT < ReaderToolbarUi::kOptionStride,
              "options fit the event packing");

void ReaderControlRows::build(const panelcontrols::Panel panel, const panelcontrols::Book& book,
                              const panelcontrols::PageValues& values, const char* fontName) {
  using panelcontrols::Control;
  using panelcontrols::kAlignPicks;
  using panelcontrols::kMarginPicks;
  using panelcontrols::kSpacingPicks;
  using panelcontrols::nearestPick;
  using Row = ReaderToolbarUi::TextRow;
  Control controls[panelcontrols::kMaxControls];
  count_ = panelcontrols::list(panel, book, controls);
  snprintf(sizeLabel_, sizeof(sizeLabel_), "%u", static_cast<unsigned>(values.fontPointSize));
  for (int i = 0; i < count_; ++i) {
    Row& r = rows_[i];
    switch (controls[i]) {
      case Control::Size:
        r = {Row::Kind::Stepper, Row::Picture::None, tr(STR_SIZE), sizeLabel_, 0, -1};
        break;
      case Control::Font:
        r = {Row::Kind::Chooser, Row::Picture::None, tr(STR_FONT), fontName, 0, -1};
        break;
      case Control::LineSpacing:
        r = {Row::Kind::Options,
             Row::Picture::LineSpacing,
             tr(STR_LINE_SPACING),
             nullptr,
             static_cast<uint8_t>(std::size(kSpacingPicks)),
             static_cast<int8_t>(nearestPick(kSpacingPicks, values.lineSpacing))};
        break;
      case Control::Margins:
        r = {Row::Kind::Options,
             Row::Picture::Margins,
             tr(STR_MARGINS),
             nullptr,
             static_cast<uint8_t>(std::size(kMarginPicks)),
             static_cast<int8_t>(nearestPick(kMarginPicks, values.screenMargin))};
        break;
      case Control::Alignment:
        r = {Row::Kind::Options,
             Row::Picture::Alignment,
             tr(STR_ALIGNMENT),
             nullptr,
             kAlignPicks,
             static_cast<int8_t>(values.paragraphAlignment < kAlignPicks ? values.paragraphAlignment : -1)};
        break;
      case Control::Orientation:
        r = {Row::Kind::Options,
             Row::Picture::Orientation,
             tr(STR_ORIENTATION_SHORT),
             nullptr,
             CrossPointSettings::ORIENTATION_COUNT,
             static_cast<int8_t>(values.orientation)};
        break;
      case Control::Writing:
        r = {Row::Kind::Options,
             Row::Picture::Writing,
             tr(STR_VERTICAL_TEXT_LABEL),
             nullptr,
             2,
             static_cast<int8_t>(values.vertical ? 1 : 0)};
        break;
      case Control::Furigana:
        r = {Row::Kind::Toggle,
             Row::Picture::None,
             book.chinese ? tr(STR_PINYIN_LABEL) : tr(STR_FURIGANA_LABEL),
             nullptr,
             0,
             static_cast<int8_t>(book.furigana ? 1 : 0)};
        break;
      case Control::FuriganaSize:
        snprintf(furiganaSizeLabel_, sizeof(furiganaSizeLabel_), tr(STR_PERCENT_VALUE_FORMAT),
                 static_cast<unsigned>((ruby::SIZE_SCALES[book.furiganaSize] * 100 + 128) / 256));
        r = {Row::Kind::Chooser,
             Row::Picture::None,
             book.chinese ? tr(STR_PINYIN_SIZE) : tr(STR_FURIGANA_SIZE),
             furiganaSizeLabel_,
             0,
             -1};
        break;
      case Control::FocusReading:
        r = {Row::Kind::Toggle,
             Row::Picture::None,
             tr(STR_FOCUS_READING),
             nullptr,
             0,
             static_cast<int8_t>(book.focusReading ? 1 : 0)};
        break;
      case Control::MoreSettings:
        r = {Row::Kind::Chooser, Row::Picture::None, tr(STR_MORE_TEXT_SETTINGS), nullptr, 0, -1};
        break;
    }
  }
}
