#pragma once

#include <algorithm>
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
  // `start` is the list's start attribute: the number of its first item.
  void open(const int depth, const bool ordered, const std::optional<CssListStyleType> ownType,
            const char* start = nullptr) {
    if (count_ == MAX_NESTING) return;
    const int32_t first = parseNumber(start).value_or(1);
    lists_[count_++] = {depth, first - 1,
                        ownType.value_or(ordered ? CssListStyleType::Decimal : CssListStyleType::Disc)};
  }
  // `depth` as it was given to open().
  void close(const int depth) {
    if (count_ > 0 && lists_[count_ - 1].depth == depth) count_--;
  }

  // The marker of the next item. Only an item that shows a number is counted. An item outside any list
  // has a bullet, also where it asks for a number. `value` is the item's value attribute: its own number,
  // which the items after it count on from.
  [[nodiscard]] ListMarker nextItem(const std::optional<CssListStyleType> ownType, const char* value = nullptr) {
    if (count_ == 0) {
      const CssListStyleType type = ownType.value_or(CssListStyleType::Disc);
      return {type == CssListStyleType::Decimal ? CssListStyleType::Disc : type, 0};
    }
    List& list = lists_[count_ - 1];
    const CssListStyleType type = ownType.value_or(list.type);
    if (type != CssListStyleType::Decimal) return {type, 0};
    list.items = parseNumber(value).value_or(list.items + 1);
    return {type, static_cast<uint16_t>(std::clamp<int32_t>(list.items, 0, UINT16_MAX))};
  }

  // A whole number from 0 to 65535; nothing for anything else, such as a negative one.
  static std::optional<int32_t> parseNumber(const char* text) {
    if (text == nullptr || *text == '\0') return std::nullopt;
    int32_t number = 0;
    for (const char* c = text; *c != '\0'; c++) {
      if (*c < '0' || *c > '9' || number > UINT16_MAX) return std::nullopt;
      number = number * 10 + (*c - '0');
    }
    if (number > UINT16_MAX) return std::nullopt;
    return number;
  }

 private:
  struct List {
    int depth = 0;
    int32_t items = 0;  // the number of the last item
    CssListStyleType type = CssListStyleType::Disc;
  };
  List lists_[MAX_NESTING];
  uint8_t count_ = 0;
};
