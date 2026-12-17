#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "lib/GfxRenderer/ScaledGlyph.h"

namespace {
// Source glyph from rows of '0'..'3' levels.
struct Glyph {
  std::vector<std::string> rows;
  int width() const { return static_cast<int>(rows[0].size()); }
  int height() const { return static_cast<int>(rows.size()); }
  int operator()(const int x, const int y) const { return rows[y][x] - '0'; }
};

std::vector<std::string> downscale(const Glyph& glyph, const int num, const int den) {
  const int dstW = scaledGlyph::scaledExtent(glyph.width(), num, den);
  const int dstH = scaledGlyph::scaledExtent(glyph.height(), num, den);
  std::vector<std::string> out(dstH, std::string(dstW, '0'));
  for (int y = 0; y < dstH; ++y) {
    const scaledGlyph::SrcSpan rows = scaledGlyph::srcSpan(y, glyph.height(), num, den);
    for (int x = 0; x < dstW; ++x) {
      out[y][x] = static_cast<char>('0' + scaledGlyph::downscaledLevel(glyph, glyph.width(), rows, x, y, num, den));
    }
  }
  return out;
}
}  // namespace

// At half scale a one-pixel stroke covers half of each destination pixel: it stays as
// mid gray instead of vanishing or turning solid black.
TEST(ScaledGlyph, HalfScaleKeepsThinStrokesAsGray) {
  const Glyph stroke{{"3000", "3000", "3000", "3000"}};
  EXPECT_EQ(downscale(stroke, 1, 2), (std::vector<std::string>{"20", "20"}));

  const Glyph block{{"3300", "3300", "0030", "0000"}};
  EXPECT_EQ(downscale(block, 1, 2), (std::vector<std::string>{"30", "01"}));
}

// 2-bit sources average their gray levels, rounded to the nearest level.
TEST(ScaledGlyph, HalfScaleAveragesGrayLevels) {
  const Glyph gray{{"1122", "1122"}};
  EXPECT_EQ(downscale(gray, 1, 2), (std::vector<std::string>{"12"}));
  const Glyph mixed{{"3210", "1000"}};
  // (3+2+1+0)/4 = 1.5 rounds up; (0+0+1+0)/4 = 0.25 rounds down to white.
  EXPECT_EQ(downscale(mixed, 1, 2), (std::vector<std::string>{"20"}));
}

// At 3/4 scale a source pixel can straddle two destination pixels and counts by the part
// each covers, so solid areas stay solid and a stroke keeps its weight.
TEST(ScaledGlyph, ThreeQuarterScaleWeighsPartialPixels) {
  const Glyph solid{{"3333", "3333", "3333", "3333"}};
  EXPECT_EQ(downscale(solid, 3, 4), (std::vector<std::string>{"333", "333", "333"}));

  // Source column 1 lies 1/3 in destination column 0 and 2/3 in column 1, so the
  // stroke becomes light gray then mid gray, keeping its total weight.
  const Glyph stroke{{"0300", "0300", "0300", "0300"}};
  EXPECT_EQ(downscale(stroke, 3, 4), (std::vector<std::string>{"120", "120", "120"}));
}

// In a small caps word, capitals keep their advance. Lowercase letters keep the companion
// font's advance, or take 3/4 of the full-size capital's when synthesized.
TEST(ScaledGlyph, SmallCapsAdvancesForMixedCase) {
  constexpr int32_t capital = 10 << 4;  // 10 px in 12.4 fixed point
  constexpr int32_t companionCapital = 8 << 4;
  // "Ab" with a companion font: A from the reader font, b as B from the companion.
  EXPECT_EQ(scaledGlyph::advanceFP(capital, false, false, false), capital);
  EXPECT_EQ(scaledGlyph::advanceFP(companionCapital, false, true, true), companionCapital);
  // Synthesis fallback: b as B scaled to 3/4, rounded.
  EXPECT_EQ(scaledGlyph::advanceFP(capital, false, true, false), 120);
  EXPECT_EQ(scaledGlyph::advanceFP(3, false, true, false), 2);
}

TEST(ScaledGlyph, SuperscriptAdvanceIsHalvedEvenForSmallCaps) {
  EXPECT_EQ(scaledGlyph::advanceFP(161, true, false, false), 81);
  EXPECT_EQ(scaledGlyph::advanceFP(161, true, true, false), 81);
}

namespace {
std::vector<std::string> magnify(const std::vector<std::string>& rows, const int scale) {
  const int w = static_cast<int>(rows[0].size());
  const int h = static_cast<int>(rows.size());
  const auto sample = [&](const int x, const int y) { return rows[y][x] - '0'; };
  std::vector<std::string> out(h * scale, std::string(w * scale, '0'));
  for (int y = 0; y < h * scale; y++) {
    for (int x = 0; x < w * scale; x++) {
      out[y][x] = static_cast<char>('0' + scaledGlyph::magnifiedLevel(sample, w, h, x, y, scale));
    }
  }
  return out;
}
}  // namespace

TEST(ScaledGlyph, MagnifyByOneCopiesTheGlyph) {
  const std::vector<std::string> rows = {"0123", "3210"};
  EXPECT_EQ(magnify(rows, 1), rows);
}

// The largest factor must not overflow: solid ink stays black and blank stays white.
TEST(ScaledGlyph, MagnifyKeepsSolidAndBlankAtEveryScale) {
  for (int scale = 2; scale <= 16; scale++) {
    const auto solid = magnify({"333", "333", "333"}, scale);
    const auto blank = magnify({"000", "000", "000"}, scale);
    for (int i = scale; i < 2 * scale; i++) {
      EXPECT_EQ(solid[i].substr(scale, scale), std::string(scale, '3')) << scale;
      EXPECT_EQ(blank[i], std::string(3 * scale, '0')) << scale;
    }
  }
}

// A one-pixel stroke in dark gray is a hairline of the font and must stay visible.
TEST(ScaledGlyph, MagnifyKeepsDarkGrayHairline) {
  for (int scale = 2; scale <= 16; scale++) {
    const auto out = magnify({"00200", "00200", "00200"}, scale);
    EXPECT_GE(out[scale + scale / 2][2 * scale + scale / 2], '1') << scale;
  }
}

// Along a one-in-four slope the edge moves in small steps, not one source pixel at a time.
TEST(ScaledGlyph, MagnifySmoothsTheStaircase) {
  std::vector<std::string> rows;
  for (int y = 0; y < 12; y++) {
    // Coverage of the edge x = 3 + y / 4, quantized as the font converter does.
    const int part = y % 4;
    rows.push_back(std::string(3 + y / 4, '3') + static_cast<char>('0' + part) + std::string(8 - y / 4, '0'));
  }
  constexpr int scale = 5;
  const auto out = magnify(rows, scale);
  size_t previous = 0;
  for (int y = scale; y < 11 * scale; y++) {
    const size_t edge = out[y].find_first_of("01");
    if (y > scale) EXPECT_LE(edge > previous ? edge - previous : previous - edge, 1u) << y;
    previous = edge;
  }
}
