#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>

#include "CrossPointSettings.h"

// The controls of the toolbar menu's Text and Page panels: which ones a book has, and the value each step
// or picture stands for.
namespace panelcontrols {

enum class Panel : uint8_t { Text, Page };

enum class Control : uint8_t {
  Size,
  Font,
  LineSpacing,
  Margins,
  Alignment,
  Orientation,
  Writing,
  Furigana,
  FuriganaSize,
  FocusReading,
  MoreSettings
};
inline constexpr int kMaxControls = 11;

struct Book {
  bool cjk = false;
  bool chinese = false;
  bool canBeVertical = false;
  bool furigana = false;
  uint8_t furiganaSize = 0;
  bool focusReading = false;
};

// The panel's controls in the order shown. `out` holds kMaxControls; returns how many there are.
inline int list(const Panel panel, const Book& book, Control* out) {
  int n = 0;
  if (panel == Panel::Text) {
    out[n++] = Control::Size;
    out[n++] = Control::Font;
    if (book.canBeVertical) out[n++] = Control::Furigana;
    if (book.canBeVertical && book.furigana) out[n++] = Control::FuriganaSize;
    if (!book.cjk) out[n++] = Control::FocusReading;
    out[n++] = Control::MoreSettings;
  } else {
    out[n++] = Control::LineSpacing;
    out[n++] = Control::Margins;
    if (!book.cjk) out[n++] = Control::Alignment;
    out[n++] = Control::Orientation;
    if (book.canBeVertical) out[n++] = Control::Writing;
  }
  return n;
}

// The values the pictures stand for.
inline constexpr uint8_t kSpacingPicks[] = {CrossPointSettings::LINE_SPACING_100, CrossPointSettings::LINE_SPACING_120,
                                            CrossPointSettings::LINE_SPACING_145, CrossPointSettings::LINE_SPACING_175};
inline constexpr uint8_t kMarginPicks[] = {CrossPointSettings::SCREEN_MARGIN_MIN, 15, 30};
static_assert(kMarginPicks[2] <= CrossPointSettings::SCREEN_MARGIN_MAX, "margin pictures in range");
// Justify, left, centre, right: the PARAGRAPH_ALIGNMENT values the pictures draw. Book's
// own style stays in the full text settings.
inline constexpr int kAlignPicks = 4;

// The picture closest to `value`, so a value set between two pictures still lights one.
template <size_t N>
int nearestPick(const uint8_t (&picks)[N], const int value) {
  int best = 0;
  for (size_t i = 1; i < N; ++i) {
    if (std::abs(picks[i] - value) < std::abs(picks[best] - value)) best = static_cast<int>(i);
  }
  return best;
}

inline int cycled(const int value, const int delta, const int count) { return (value + delta + count) % count; }

// The value after a tap on picture `option`, or for option < 0 after `step` through every value.
// Alignment steps through its pictures only.
inline uint8_t changedLineSpacing(const uint8_t value, const int option, const int step) {
  return option >= 0
             ? kSpacingPicks[option % std::size(kSpacingPicks)]
             : static_cast<uint8_t>(std::clamp(value + step, 0, CrossPointSettings::LINE_COMPRESSION_COUNT - 1));
}
inline uint8_t changedMargin(const uint8_t value, const int option, const int step) {
  return option >= 0 ? kMarginPicks[option % std::size(kMarginPicks)]
                     : static_cast<uint8_t>(std::clamp(value + step * CrossPointSettings::SCREEN_MARGIN_STEP,
                                                       static_cast<int>(CrossPointSettings::SCREEN_MARGIN_MIN),
                                                       static_cast<int>(CrossPointSettings::SCREEN_MARGIN_MAX)));
}
inline uint8_t changedAlignment(const uint8_t value, const int option, const int step) {
  return static_cast<uint8_t>(option >= 0 ? option % kAlignPicks
                                          : cycled(value < kAlignPicks ? value : 0, step, kAlignPicks));
}
inline uint8_t changedOrientation(const uint8_t value, const int option, const int step) {
  return static_cast<uint8_t>(option >= 0 ? option % CrossPointSettings::ORIENTATION_COUNT
                                          : cycled(value, step, CrossPointSettings::ORIENTATION_COUNT));
}

struct PageValues {
  uint8_t fontPointSize = 0;
  uint8_t lineSpacing = 0;
  uint8_t screenMargin = 0;
  uint8_t paragraphAlignment = 0;
  uint8_t orientation = 0;
  bool vertical = false;
};

// Page panel on button boards (Left/Right) and the Size stepper's taps edit this draft and only
// the panel redraws. It is applied in one re-layout when the toolbar closes (Confirm on a Page
// row, Back, or leaving).
class PageDraft {
 public:
  bool active() const { return active_; }
  const PageValues& values() const { return values_; }
  // `now`: the values in effect, which the first step starts from.
  void start(const PageValues& now) {
    values_ = now;
    active_ = true;
  }
  // Ends the draft; the caller applies what it returns.
  PageValues take() {
    active_ = false;
    return values_;
  }
  void drop() { active_ = false; }

  void setPointSize(const uint8_t size) { values_.fontPointSize = size; }
  // From picture to picture, so each press moves the frame (More text settings has the values between).
  void step(const Control control, const int step) {
    switch (control) {
      case Control::LineSpacing:
        values_.lineSpacing = steppedPick(kSpacingPicks, values_.lineSpacing, step);
        break;
      case Control::Margins:
        values_.screenMargin = steppedPick(kMarginPicks, values_.screenMargin, step);
        break;
      case Control::Alignment:
        values_.paragraphAlignment = changedAlignment(values_.paragraphAlignment, -1, step);
        break;
      case Control::Orientation:
        values_.orientation = changedOrientation(values_.orientation, -1, step);
        break;
      case Control::Writing:
        values_.vertical = !values_.vertical;
        break;
      default:
        break;
    }
  }

 private:
  template <size_t N>
  static uint8_t steppedPick(const uint8_t (&picks)[N], const uint8_t value, const int step) {
    return picks[std::clamp(nearestPick(picks, value) + step, 0, static_cast<int>(N) - 1)];
  }

  bool active_ = false;
  PageValues values_;
};

}  // namespace panelcontrols
