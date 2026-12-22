#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>

#include "css/CssStyle.h"

// The Japanese and Chinese counter styles of CSS Counter Styles Level 3. Every character they use is three
// bytes of UTF-8.
namespace cjk_counter {

inline constexpr char DECIMAL_DIGITS[] = "〇一二三四五六七八九";
inline constexpr char CHINESE_DIGITS[] = "零一二三四五六七八九";
inline constexpr char FORMAL_DIGITS[] = "零壱弐参四伍六七八九";
inline constexpr char MARKERS[] = "十百千";
inline constexpr char FORMAL_MARKERS[] = "拾百阡";
inline constexpr char HIRAGANA[] =
    "あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわゐゑをん";
inline constexpr char KATAKANA[] =
    "アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワヰヱヲン";
inline constexpr char HIRAGANA_IROHA[] =
    "いろはにほへとちりぬるをわかよたれそつねならむうゐのおくやまけふこえてあさきゆめみしゑひもせす";
inline constexpr char KATAKANA_IROHA[] =
    "イロハニホヘトチリヌルヲワカヨタレソツネナラムウヰノオクヤマケフコエテアサキユメミシヱヒモセス";
inline constexpr size_t CHAR_BYTES = 3;

// Appends character `index` of `chars` at `out`; returns the end.
inline char* put(char* out, const char* chars, const unsigned index) {
  for (size_t i = 0; i < CHAR_BYTES; i++) *out++ = chars[index * CHAR_BYTES + i];
  return out;
}

// "一〇五": one digit for each decimal digit.
inline char* digits(char* out, unsigned number) {
  char reversed[5];
  int count = 0;
  do {
    reversed[count++] = static_cast<char>(number % 10);
    number /= 10;
  } while (number > 0 && count < 5);
  while (count > 0) out = put(out, DECIMAL_DIGITS, static_cast<unsigned>(reversed[--count]));
  return out;
}

// "千二百五" style, for 0 to 9999. `oneBeforeMarker` writes the digit one before 十, 百 and 千 (壱拾, 一百), but
// cjk-ideographic leaves it off from 10 to 19. `zeros`: one 零 stands for skipped places between digits.
inline char* ideographic(char* out, const unsigned number, const char* digitChars, const char* markerChars,
                         const bool oneBeforeMarker, const bool zeros) {
  if (number == 0) return put(out, digitChars, 0);
  static constexpr unsigned PLACES[] = {1000, 100, 10, 1};
  bool started = false;
  bool skipped = false;
  for (int place = 0; place < 4; place++) {
    const unsigned digit = number / PLACES[place] % 10;
    if (digit == 0) {
      skipped = started;
      continue;
    }
    if (skipped && zeros) out = put(out, digitChars, 0);
    skipped = false;
    const bool marker = place < 3;
    const bool tensOnly = place == 2 && !started && zeros;  // 十二 rather than 一十二
    if (digit != 1 || !marker || (oneBeforeMarker && !tensOnly)) out = put(out, digitChars, digit);
    if (marker) out = put(out, markerChars, static_cast<unsigned>(2 - place));
    started = true;
  }
  return out;
}

// あ, い ... ん, then ああ, あい: a counter with no zero over the `count` characters of `chars`, each
// `bytes` long (1 for a to z). `number` is 1 or more.
inline char* alphabetic(char* out, unsigned number, const char* chars, const unsigned count,
                        const size_t bytes = CHAR_BYTES) {
  unsigned reversed[4];
  int length = 0;
  while (number > 0 && length < 4) {
    number--;
    reversed[length++] = number % count;
    number /= count;
  }
  while (length > 0) {
    const char* c = chars + reversed[--length] * bytes;
    for (size_t i = 0; i < bytes; i++) *out++ = c[i];
  }
  return out;
}

}  // namespace cjk_counter

// Letters and roman numerals for list markers.
namespace letter_counter {

inline constexpr char LOWER_GREEK[] = "αβγδεζηθικλμνξοπρστυφχψω";  // 2 bytes of UTF-8 each

// "mcmxciv" for 1 to 3999.
inline char* roman(char* out, unsigned number, const bool upper) {
  static constexpr unsigned VALUES[] = {1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1};
  static constexpr const char* SYMBOLS[] = {"m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
  for (size_t i = 0; i < std::size(VALUES); i++) {
    for (; number >= VALUES[i]; number -= VALUES[i]) {
      for (const char* c = SYMBOLS[i]; *c != '\0'; c++) *out++ = upper ? static_cast<char>(*c - 'a' + 'A') : *c;
    }
  }
  return out;
}

}  // namespace letter_counter

// What a list item's marker says. Where it goes on the page is up to each reader.
struct ListMarker {
  // Enough for the longest marker, "九千九百九十九" (7 characters of 3 bytes), and a suffix of 3 bytes after it.
  static constexpr size_t TEXT_SIZE = 28;

  CssListStyleType type = CssListStyleType::NoMarker;
  uint16_t number = 0;  // counted types only

  [[nodiscard]] bool visible() const { return type != CssListStyleType::NoMarker; }
  // Digits, letters or a roman numeral in one cell: "12", "b", "iv".
  [[nodiscard]] bool isLetterOrNumber() const {
    return type == CssListStyleType::Decimal ||
           (type >= CssListStyleType::LowerAlpha && type <= CssListStyleType::LowerGreek);
  }
  // Japanese or Chinese characters, "十二": one cell for each in a vertical column.
  [[nodiscard]] bool isCjk() const {
    return type >= CssListStyleType::CjkDecimal && type <= CssListStyleType::KatakanaIroha;
  }
  // This marker as fontId can draw it: a Greek one in numbers when the font lacks one of its letters.
  // Layout decides it, so a cached page holds what the font it was built with can draw.
  template <typename Renderer>
  [[nodiscard]] ListMarker forFont(const Renderer& renderer, const int fontId) const {
    if (type != CssListStyleType::LowerGreek) return *this;
    char text[TEXT_SIZE];
    format(text);
    for (const char* p = text; p[0] != '\0' && p[1] != '\0'; p += 2) {  // LOWER_GREEK: 2 bytes a letter
      const uint32_t cp = (static_cast<uint32_t>(p[0] & 0x1F) << 6) | static_cast<uint32_t>(p[1] & 0x3F);
      if (!renderer.ownFaceHasCodepoint(fontId, cp)) return ListMarker{CssListStyleType::Decimal, number};
    }
    return *this;
  }
  // Whether the item takes a number in the list's count.
  [[nodiscard]] bool isCounted() const { return isLetterOrNumber() || isCjk(); }

  // "12", "b", "十二" or a bullet; empty without a marker.
  void format(char (&out)[TEXT_SIZE]) const {
    out[0] = '\0';
    const char* bullet = "";
    char* end = out;
    switch (type) {
      case CssListStyleType::NoMarker:
        return;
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
      case CssListStyleType::CjkDecimal:
        end = cjk_counter::digits(out, number);
        break;
      case CssListStyleType::CjkIdeographic:
      case CssListStyleType::JapaneseInformal:
      case CssListStyleType::JapaneseFormal: {
        // Past 9999 these styles fall back to cjk-decimal.
        if (number > 9999) {
          end = cjk_counter::digits(out, number);
          break;
        }
        const bool formal = type == CssListStyleType::JapaneseFormal;
        const bool chinese = type == CssListStyleType::CjkIdeographic;
        end = cjk_counter::ideographic(out, number,
                                       formal    ? cjk_counter::FORMAL_DIGITS
                                       : chinese ? cjk_counter::CHINESE_DIGITS
                                                 : cjk_counter::DECIMAL_DIGITS,
                                       formal ? cjk_counter::FORMAL_MARKERS : cjk_counter::MARKERS, formal || chinese,
                                       chinese);
        break;
      }
      case CssListStyleType::Hiragana:
      case CssListStyleType::Katakana:
      case CssListStyleType::HiraganaIroha:
      case CssListStyleType::KatakanaIroha:
      case CssListStyleType::LowerAlpha:
      case CssListStyleType::UpperAlpha:
      case CssListStyleType::LowerGreek: {
        // A kana or letter counter has no zero: 0 falls back to decimal.
        if (number == 0) {
          snprintf(out, sizeof(out), "0");
          return;
        }
        if (type == CssListStyleType::LowerGreek) {
          end = cjk_counter::alphabetic(out, number, letter_counter::LOWER_GREEK, 24, 2);
          break;
        }
        if (type == CssListStyleType::LowerAlpha || type == CssListStyleType::UpperAlpha) {
          end = cjk_counter::alphabetic(
              out, number,
              type == CssListStyleType::LowerAlpha ? "abcdefghijklmnopqrstuvwxyz" : "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 26,
              1);
          break;
        }
        const bool iroha = type == CssListStyleType::HiraganaIroha || type == CssListStyleType::KatakanaIroha;
        const char* chars = type == CssListStyleType::Hiragana        ? cjk_counter::HIRAGANA
                            : type == CssListStyleType::Katakana      ? cjk_counter::KATAKANA
                            : type == CssListStyleType::HiraganaIroha ? cjk_counter::HIRAGANA_IROHA
                                                                      : cjk_counter::KATAKANA_IROHA;
        end = cjk_counter::alphabetic(out, number, chars, iroha ? 47 : 48);
        break;
      }
      case CssListStyleType::LowerRoman:
      case CssListStyleType::UpperRoman:
        // Roman numerals go from 1 to 3999; other numbers are decimal.
        if (number == 0 || number > 3999) {
          snprintf(out, sizeof(out), "%u", static_cast<unsigned>(number));
          return;
        }
        end = letter_counter::roman(out, number, type == CssListStyleType::UpperRoman);
        break;
    }
    if (end != out) {
      *end = '\0';
      return;
    }
    snprintf(out, sizeof(out), "%s", bullet);
  }

  // Characters of format(): what a vertical column gives the marker, one cell each.
  [[nodiscard]] uint8_t characterCount() const {
    char text[TEXT_SIZE];
    format(text);
    uint8_t count = 0;
    for (const char* c = text; *c != '\0'; c++) count += (static_cast<uint8_t>(*c) & 0xC0) != 0x80;
    return count;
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
      return {ListMarker{type, 0}.isCounted() ? CssListStyleType::Disc : type, 0};
    }
    List& list = lists_[count_ - 1];
    const CssListStyleType type = ownType.value_or(list.type);
    if (!ListMarker{type, 0}.isCounted()) return {type, 0};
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
