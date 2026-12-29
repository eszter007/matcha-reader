#pragma once

#include <cctype>
#include <cstddef>
#include <string_view>

// Finds the senses of a dictionary entry written as one run of text: "du: a) form of address; b) one". A marker counts
// only as the next one in its order (1. 2. 3., and a) b) c) inside each), outside round brackets and after a
// punctuation mark. The first of a series needs a colon or a closing bracket before it. So "(2 a)" and "geb. 1. Mai"
// are no markers.
class SenseMarkers {
 public:
  struct Marker {
    size_t length = 0;        // 0: no marker here
    bool startsLine = false;  // not at the start of the text, nor for the letter in "1. a)"
  };

  // The marker at pos. Call it for each position of the text in order, and go on after the marker it returns.
  Marker next(const std::string_view text, const size_t pos) {
    if (pos >= text.size()) return {};
    // Not square ones: Duden also writes "[" for "from" and never closes it.
    if (text[pos] == '(') openBrackets_++;
    if (text[pos] == ')' && openBrackets_ > 0) openBrackets_--;
    if (openBrackets_ > 0) return {};
    if (pos != 0 && !isSpace(text[pos - 1])) return {};
    size_t end = pos;
    int number = 0;
    while (end < text.size() && end - pos < 2 && text[end] >= '0' && text[end] <= '9') {
      number = number * 10 + (text[end++] - '0');
    }
    const bool isNumber = end > pos;
    const char letter = text[pos];
    if (!isNumber) end++;
    if (end + 1 >= text.size() || text[end] != (isNumber ? '.' : ')') || !isSpace(text[end + 1])) return {};
    if (isNumber ? number != nextNumber_ : letter != nextLetter_) return {};

    size_t before = pos;
    while (before > 0 && isSpace(text[before - 1])) before--;
    const bool afterMarker = before != 0 && before == markerEnd_;
    const bool first = isNumber ? number == 1 : letter == 'a';
    const std::string_view punctuation = first ? ":)]" : ".;:!?)]";
    if (before != 0 && !afterMarker && punctuation.find(text[before - 1]) == std::string_view::npos) return {};

    if (isNumber) {
      nextNumber_++;
      nextLetter_ = 'a';
    } else {
      nextLetter_++;
    }
    markerEnd_ = end + 1;
    return {.length = markerEnd_ - pos, .startsLine = before != 0 && !afterMarker};
  }

 private:
  static bool isSpace(const char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

  int nextNumber_ = 1;
  char nextLetter_ = 'a';
  size_t markerEnd_ = 0;
  int openBrackets_ = 0;
};
