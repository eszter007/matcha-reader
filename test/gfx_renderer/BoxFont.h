#pragma once

#include <EpdFontFamily.h>

#include <cstdint>
#include <map>
#include <vector>

constexpr uint8_t LIGHT = 1, DARK = 2, BLACK = 3;

// A 2-bit font of rectangles: each glyph is one level inside, with an optional other level at its top and left edges.
class BoxFont {
 public:
  explicit BoxFont(const int ascender) {
    data.ascender = ascender;
    data.advanceY = static_cast<uint8_t>(ascender + 6);
    data.is2Bit = true;
  }
  BoxFont(const BoxFont&) = delete;
  BoxFont& operator=(const BoxFont&) = delete;
  void add(const uint32_t cp, const int width, const int height, const int advance, const uint8_t edge = BLACK,
           const int bottom = 0) {
    EpdGlyph glyph{};
    glyph.width = static_cast<uint8_t>(width);
    glyph.height = static_cast<uint8_t>(height);
    glyph.advanceX = static_cast<uint16_t>(fp4::fromPixel(advance));
    glyph.top = static_cast<int16_t>(bottom + height);
    glyph.dataOffset = static_cast<uint32_t>(bitmap.size());
    bitmap.resize(bitmap.size() + (width * height + 3) / 4);
    for (int i = 0; i < width * height; i++) {
      const uint8_t level = i < width || i % width == 0 ? edge : BLACK;
      bitmap[glyph.dataOffset + i / 4] |= static_cast<uint8_t>(level << (6 - i % 4 * 2));
    }
    glyphs[cp] = glyph;
  }
  EpdFontFamily family() {
    table.clear();
    intervals.clear();
    for (const auto& [cp, glyph] : glyphs) {
      intervals.push_back({cp, cp, static_cast<uint32_t>(table.size())});
      table.push_back(glyph);
    }
    data.bitmap = bitmap.data();
    data.glyph = table.data();
    data.intervals = intervals.data();
    data.intervalCount = static_cast<uint32_t>(intervals.size());
    return EpdFontFamily(12, &font);
  }

 private:
  std::map<uint32_t, EpdGlyph> glyphs;
  std::vector<EpdGlyph> table;
  std::vector<EpdUnicodeInterval> intervals;
  std::vector<uint8_t> bitmap;
  EpdFontData data{};
  EpdFont font{&data};
};
