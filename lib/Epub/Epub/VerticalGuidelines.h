#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

#include "VerticalParsedText.h"

// Where the reading guidelines of a vertical page stand: one on the left of each column that holds body text.
struct VerticalGuidelines {
  static constexpr size_t MAX_COLUMNS = 64;
  // Text from 1.25 times the body size on counts as a heading.
  static constexpr int HEADING_SCALE8 = 10;

  int16_t textLeft[MAX_COLUMNS];  // left edge of the column's text; set for the columns in bodyColumns
  uint64_t bodyColumns = 0;       // bit n: column n has a guideline
  int gapPx = 0;                  // from the text to the line
  int heightPx = 0;               // of a full column

  VerticalGuidelines(const VerticalPage& page, const int cellPx, const int characterSpacingPx) {
    std::fill(std::begin(textLeft), std::end(textLeft), INT16_MAX);
    if (page.isImagePage() || page.rowsPerColumn == 0) return;
    // Up to the body size, a column is as wide as its largest character, blanks and images included.
    uint8_t widest8[MAX_COLUMNS] = {};
    const auto scaleOf = [](const VerticalGlyph& g) {
      return g.scale8 == 0 || VerticalParsedText::isImageMarker(g.codepoint) ? 8 : static_cast<int>(g.scale8);
    };
    for (const VerticalGlyph& g : page.glyphs) {
      if (g.column >= MAX_COLUMNS) continue;
      widest8[g.column] = static_cast<uint8_t>(std::max<int>(widest8[g.column], std::min(8, scaleOf(g))));
    }
    for (const VerticalGlyph& g : page.glyphs) {
      if (g.column >= MAX_COLUMNS || g.codepoint == ' ' || g.codepoint == 0x3000) continue;
      const int scale8 = scaleOf(g);
      const bool image = VerticalParsedText::isImageMarker(g.codepoint);
      // Smaller text is centred on the column's axis.
      const int inset = cellPx * std::max(0, widest8[g.column] - scale8) / 16;
      textLeft[g.column] = std::min(textLeft[g.column], static_cast<int16_t>(g.x - inset));
      if (!image && scale8 < HEADING_SCALE8) bodyColumns |= uint64_t{1} << g.column;
    }
    // Close to its own column: the ruby of the next one stands on the other side of the gap.
    gapPx = std::max(2, cellPx / 8);
    heightPx = (page.rowsPerColumn - 1) * verticalRowPitchPx(cellPx, characterSpacingPx) + cellPx;
  }

  bool has(const size_t column) const { return column < MAX_COLUMNS && (bodyColumns >> column & 1) != 0; }
  int lineX(const size_t column) const { return textLeft[column] - gapPx; }
};
