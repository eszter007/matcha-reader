#pragma once

#include <algorithm>
#include <cstdint>

// Scaled-glyph rules shared by text drawing and measurement. No dependency on
// GfxRenderer, so the host tests exercise them directly.
namespace scaledGlyph {

// SUP/SUB glyphs draw at half size.
constexpr int SUP_SUB_SCALE_NUM = 1;
constexpr int SUP_SUB_SCALE_DEN = 2;

// Synthesized small caps draw the full-size capitals at this scale.
constexpr int SMALL_CAPS_SCALE_NUM = 3;
constexpr int SMALL_CAPS_SCALE_DEN = 4;

// Destination size of n source pixels scaled by scaleNum/scaleDen, rounded up so edge
// rows and columns aren't clipped.
constexpr int scaledExtent(const int n, const int scaleNum, const int scaleDen) {
  return (n * scaleNum + scaleDen - 1) / scaleDen;
}

// 12.4 fixed-point advance of one glyph: halved for SUP/SUB, scaled for a small cap
// synthesized from the full-size capital. A small cap from the smaller companion font
// already has its own size, so its advance is kept.
constexpr int32_t advanceFP(const int32_t advance, const bool supSub, const bool smallCap,
                            const bool fromCompanionFont) {
  if (supSub) return (advance * SUP_SUB_SCALE_NUM + SUP_SUB_SCALE_DEN / 2) / SUP_SUB_SCALE_DEN;
  if (smallCap && !fromCompanionFont) {
    return (advance * SMALL_CAPS_SCALE_NUM + SMALL_CAPS_SCALE_DEN / 2) / SMALL_CAPS_SCALE_DEN;
  }
  return advance;
}

// Source pixels [begin, end) that destination pixel dst covers along one axis of length
// srcLen, scaled by scaleNum/scaleDen <= 1.
struct SrcSpan {
  int begin;
  int end;
};

constexpr SrcSpan srcSpan(const int dst, const int srcLen, const int scaleNum, const int scaleDen) {
  const int begin = dst * scaleDen / scaleNum;
  const int end = std::min(srcLen, std::max(begin + 1, ((dst + 1) * scaleDen + scaleNum - 1) / scaleNum));
  return {begin, end};
}

// 2bpp level (0 white .. 3 black) of destination pixel (dstX, dstY) of a srcW-wide glyph
// scaled by scaleNum/scaleDen <= 1. rows is srcSpan(dstY, srcH, ...), computed once per
// destination row. Each source pixel counts by the part of it the destination pixel
// covers, so strokes keep their weight; the mean is rounded. sample(x, y) returns the
// source level 0..3.
template <typename Sample>
inline int downscaledLevel(const Sample& sample, const int srcW, const SrcSpan rows, const int dstX, const int dstY,
                           const int scaleNum, const int scaleDen) {
  const SrcSpan cols = srcSpan(dstX, srcW, scaleNum, scaleDen);
  int coverage = 0;
  for (int y = rows.begin; y < rows.end; y++) {
    const int wy = std::min((y + 1) * scaleNum, (dstY + 1) * scaleDen) - std::max(y * scaleNum, dstY * scaleDen);
    for (int x = cols.begin; x < cols.end; x++) {
      const int wx = std::min((x + 1) * scaleNum, (dstX + 1) * scaleDen) - std::max(x * scaleNum, dstX * scaleDen);
      coverage += sample(x, y) * wx * wy;
    }
  }
  const int area = scaleDen * scaleDen;  // full weight of one destination pixel
  return (2 * coverage + area) / (2 * area);
}

// Largest factor magnifiedLevel() takes; its 32-bit sums overflow at twice this.
constexpr int MAX_MAGNIFY_SCALE = 16;

// 2bpp level (0 white .. 3 black) of destination pixel (dstX, dstY) of a srcW x srcH glyph
// magnified by a whole factor of at most MAX_MAGNIFY_SCALE. A quadratic B-spline over 3x3 source pixels smooths
// the steps of the source grid out of the outline, and the result is steepened so the gray edge
// stays about one destination pixel wide. The edge sits just below half ink: smoothing thins strokes,
// and a one-pixel stroke drawn in dark gray has to survive it. sample(x, y) returns the source
// level 0..3.
template <typename Sample>
inline int magnifiedLevel(const Sample& sample, const int srcW, const int srcH, const int dstX, const int dstY,
                          const int scale) {
  const int srcX = dstX / scale;
  const int srcY = dstY / scale;
  if (scale == 1) return sample(srcX, srcY);
  const int full = 2 * scale;
  const int total = 2 * full * full;  // the three weights of one axis add up to this
  const int px = 2 * (dstX % scale) + 1;
  const int py = 2 * (dstY % scale) + 1;
  const int wx[3] = {(full - px) * (full - px), total - (full - px) * (full - px) - px * px, px * px};
  const int wy[3] = {(full - py) * (full - py), total - (full - py) * (full - py) - py * py, py * py};
  int32_t ink = 0;  // 0 .. 3 * total * total
  for (int j = 0; j < 3; j++) {
    const int y = srcY + j - 1;
    if (y < 0 || y >= srcH) continue;
    int32_t row = 0;
    for (int i = 0; i < 3; i++) {
      const int x = srcX + i - 1;
      if (x >= 0 && x < srcW) row += sample(x, y) * wx[i];
    }
    ink += row * wy[j];
  }
  // 1.5 + (ink - 1.4) * scale, rounded, with ink in levels.
  const int32_t unit = 5 * total * total;
  const int32_t steep = 2 * unit + (5 * ink - 7 * total * total) * scale;
  return steep <= 0 ? 0 : static_cast<int>(std::min<int32_t>(3, steep / unit));
}

}  // namespace scaledGlyph
