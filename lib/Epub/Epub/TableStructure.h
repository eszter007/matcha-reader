#pragma once

#include <strings.h>

#include <algorithm>
#include <cstdint>

// The table open at one point of a chapter: its nesting, its cells and the rows a cell spans. Where the
// cells go on the page is up to each reader. Callers open rows and cells only at depth 1: a table in a
// cell is part of that cell.
class TableStructure {
 public:
  struct Span {
    uint16_t columns = 1;
    uint16_t rows = 1;
  };

  static bool isTable(const char* name) { return strcasecmp(name, "table") == 0; }
  static bool isRow(const char* name) { return strcasecmp(name, "tr") == 0; }
  static bool isHeaderCell(const char* name) { return strcasecmp(name, "th") == 0; }
  static bool isCell(const char* name) { return strcasecmp(name, "td") == 0 || isHeaderCell(name); }
  static bool isPart(const char* name) { return isTable(name) || isRow(name) || isCell(name); }

  // 0 outside a table, 1 in one, more in a table inside it.
  [[nodiscard]] int depth() const { return depth_; }
  [[nodiscard]] bool isOpen() const { return depth_ > 0; }
  [[nodiscard]] bool inCell() const { return inCell_; }

  void clear() { *this = {}; }
  void openTable() { depth_++; }
  void closeTable() {
    if (depth_ > 0) depth_--;
    if (depth_ == 0) clear();
  }
  // True when a cell of a row above reaches into this one.
  bool openRow() {
    inCell_ = false;
    const bool spanned = spannedRows_ > 0;
    if (spanned && spannedRows_ != UINT16_MAX) spannedRows_--;
    return spanned;
  }
  // `atts` are the attributes of the <td> or <th>: names and values in turn, ending with a null.
  Span openCell(const char* const* atts) {
    inCell_ = true;
    Span span;
    for (int i = 0; atts && atts[i]; i += 2) {
      if (strcasecmp(atts[i], "colspan") == 0) span.columns = parseSpan(atts[i + 1]);
      if (strcasecmp(atts[i], "rowspan") == 0) span.rows = parseSpan(atts[i + 1]);
    }
    if (span.rows > 1) {
      const uint16_t below = span.rows == UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(span.rows - 1);
      spannedRows_ = std::max(spannedRows_, below);
    }
    return span;
  }
  void closeCell() { inCell_ = false; }

 private:
  // 0 means "to the end" (UINT16_MAX). Anything that is not a number counts as 1.
  static uint16_t parseSpan(const char* value) {
    if (!value || value[0] == '\0') return 1;
    uint32_t span = 0;
    for (const char* current = value; *current != '\0'; ++current) {
      if (*current < '0' || *current > '9') return 1;
      const uint32_t digit = static_cast<uint32_t>(*current - '0');
      if (span > (UINT16_MAX - digit) / 10) return UINT16_MAX;
      span = span * 10 + digit;
    }
    return span == 0 ? UINT16_MAX : static_cast<uint16_t>(span);
  }

  int depth_ = 0;
  uint16_t spannedRows_ = 0;  // rows still to come that a cell above reaches into
  bool inCell_ = false;
};
