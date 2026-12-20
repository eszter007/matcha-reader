#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>

#include "css/CssStyle.h"

// What a list item's marker says. Where it goes on the page is up to each reader.
struct ListMarker {
  // Enough for the longest marker, "65535", and a full stop after it.
  static constexpr size_t TEXT_SIZE = 8;

  CssListStyleType type = CssListStyleType::NoMarker;
  uint16_t number = 0;  // Decimal only

  [[nodiscard]] bool visible() const { return type != CssListStyleType::NoMarker; }
  [[nodiscard]] bool isNumber() const { return type == CssListStyleType::Decimal; }

  // "12" or a bullet; empty without a marker.
  void format(char (&out)[TEXT_SIZE]) const {
    const char* bullet = "";
    switch (type) {
      case CssListStyleType::NoMarker:
        break;
      case CssListStyleType::Decimal:
        snprintf(out, sizeof(out), "%u", static_cast<unsigned>(number));
        return;
      case CssListStyleType::Disc:
        bullet = "\xe2\x80\xa2";  // •
        break;
      case CssListStyleType::Circle:
        bullet = "\xe2\x97\x8b";  // ○
        break;
      case CssListStyleType::Square:
        bullet = "\xe2\x96\xa0";  // ■
        break;
    }
    snprintf(out, sizeof(out), "%s", bullet);
  }
};

// The lists open at one point of a chapter: nesting, item numbers and marker types. A list is known by
// the depth of its element, so an end tag that opened no list here (a hidden one) closes nothing.
class ListMarkers {
 public:
  // Lists nested deeper than this count on in the innermost one kept.
  static constexpr uint8_t MAX_NESTING = 8;

  void clear() { count_ = 0; }

  // `ownType` is the list-style-type of the element itself. Without one, <ol> counts and <ul> has discs.
  void open(const int depth, const bool ordered, const std::optional<CssListStyleType> ownType) {
    if (count_ == MAX_NESTING) return;
    lists_[count_++] = {depth, 0, ownType.value_or(ordered ? CssListStyleType::Decimal : CssListStyleType::Disc)};
  }
  // `depth` as it was given to open().
  void close(const int depth) {
    if (count_ > 0 && lists_[count_ - 1].depth == depth) count_--;
  }

  // The marker of the next item. Only an item that shows a number is counted. An item outside any list
  // has a bullet, also where it asks for a number.
  [[nodiscard]] ListMarker nextItem(const std::optional<CssListStyleType> ownType) {
    if (count_ == 0) {
      const CssListStyleType type = ownType.value_or(CssListStyleType::Disc);
      return {type == CssListStyleType::Decimal ? CssListStyleType::Disc : type, 0};
    }
    List& list = lists_[count_ - 1];
    const CssListStyleType type = ownType.value_or(list.type);
    if (type != CssListStyleType::Decimal) return {type, 0};
    return {type, ++list.items};
  }

 private:
  struct List {
    int depth = 0;
    uint16_t items = 0;
    CssListStyleType type = CssListStyleType::Disc;
  };
  List lists_[MAX_NESTING];
  uint8_t count_ = 0;
};
