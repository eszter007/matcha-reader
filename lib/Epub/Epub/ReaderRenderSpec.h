#pragma once
#include <algorithm>
#include <cstdint>

#include "RubySize.h"

// The resolved text-rendering configuration a reader hands to the layout
// engine. Section-cache validation keys on every field: a section file built
// with a different spec is discarded and rebuilt.
//
// Build one via CrossPointSettings::readerRenderSpec(width, height), which
// fills every field: the settings-derived ones from the store, the viewport
// from the caller. Taking the viewport as arguments is what keeps a spec from
// existing in a half-filled state — the 0 defaults below are a last-resort
// backstop (a 0x0 viewport lays out nothing), not an invitation to omit it.
struct ReaderRenderSpec {
  int fontId = 0;
  float lineCompression = 1.0f;  // Multiplier of font size in pixels, independent of advanceY.
  // The vertical column-gap step (0 tight .. 2 wide), derived from the Line Spacing setting. Vertical text sets its
  // column gap in quarter ems from this step; lineCompression above is the same setting as horizontal reads it.
  uint8_t lineSpacingLevel = 1;
  bool extraParagraphSpacing = false;
  uint8_t paragraphIndentSpaces = 2;
  int8_t characterSpacing = 0;
  uint8_t wordSpacingPercent = 100;
  uint8_t paragraphAlignment = 0;
  uint16_t viewportWidth = 0;
  uint16_t viewportHeight = 0;
  bool hyphenationEnabled = false;
  bool embeddedStyle = true;
  uint8_t imageRendering = 0;
  bool focusReadingEnabled = false;
  // Matcha: honour the book's own horizontal CSS margins. Part of the spec because the
  // section cache keys on it -- a book laid out with and without them differs.
  bool honorBookInsets = false;
  // Matcha: furigana is drawn above the ascender, so a ruby-carrying line reserves extra
  // leading for it. With furigana off that room is empty, and the page reads looser than it
  // needs to -- vertical already tightens for the same reason (see the two column-gap tables
  // in VerticalSection). Part of the spec because the layout changes:
  // toggling it has to rebuild the section, not just stop drawing the annotations.
  //
  // Per-book (the reader's furigana override), so callers set it like fontId rather than
  // taking it from the store. Layout and drawing must agree on it: TextBlock::render shifts
  // words down by exactly the reserve this adds.
  bool furiganaEnabled = true;
  // Matcha: furigana size, an index into ruby::SIZE_SCALES (40/50/60/70 % of the base). Per book
  // like furiganaEnabled. A larger size reserves more room above a line and between columns.
  uint8_t furiganaSize = ruby::DEFAULT_SIZE;
  // Matcha: drop the ruby the furigana tools generated (ruby::GENERATED_CLASS) and keep the
  // book's own. Only meaningful with furiganaEnabled. Per book like furiganaEnabled.
  bool generatedRubyHidden = false;
  // The scale ruby is laid out and drawn at (8.8, RubySize.h), from furiganaSize. Set by the
  // reader with furiganaSize; the cache key.
  uint16_t rubyScale = ruby::HALF;
  // Matcha, vertical text: the margin right of the text area, bezel inset included. The first
  // column's ruby is drawn there, and where it is narrower than the ruby the layout holds back
  // the difference. Set by the reader like fontId; 0 (the default) reserves the full ruby width.
  uint16_t rightMarginPx = 0;
  // Matcha: which publisher fonts were loaded for the book (BookFonts::load), 0 for none. Set by
  // the reader like fontId; a book laid out with and without them differs.
  uint32_t bookFontsSignature = 0;
  // Matcha: the font that supplies the Latin letters fontId lacks, 0 when it has them. Their widths
  // are in the saved pages. Set by the reader like fontId.
  int companionFontId = 0;
  // Adds a font id to a cache key of fonts.
  static constexpr uint32_t mixFontKey(const uint32_t key, const int font) {
    return (key ^ static_cast<uint32_t>(font)) * 16777619u;
  }
  // Cache key of the fonts beside fontId: equal to bookFontsSignature when there is no companion.
  constexpr uint32_t extraFontsKey() const {
    return companionFontId == 0 ? bookFontsSignature : mixFontKey(bookFontsSignature, companionFontId);
  }

  bool operator==(const ReaderRenderSpec&) const = default;
};

// Stable signature for clipping anchors. Page-local word ordinals are valid
// only for the exact layout that produced them. Only clippings without text offsets, most of them from
// older firmware, are placed by it: a new value here takes the highlight off those already saved. That is why
// paragraphIndentSpaces and honorBookInsets are left out.
inline uint32_t readerRenderSpecSignature(const ReaderRenderSpec& spec) {
  uint32_t signature = 2166136261U;
  const auto mix = [&signature](const uint32_t value) {
    signature ^= value;
    signature *= 16777619U;
  };
  // Bump when the same spec values lay out differently, so old clipping word ranges stop matching.
  constexpr uint32_t LAYOUT_SIGNATURE_VERSION = 2;
  mix(LAYOUT_SIGNATURE_VERSION);
  mix(static_cast<uint32_t>(spec.fontId));
  mix(static_cast<uint32_t>(spec.lineCompression * 1000.0f));
  mix(spec.extraParagraphSpacing);
  mix(static_cast<uint8_t>(spec.characterSpacing));
  mix(spec.wordSpacingPercent);
  mix(spec.paragraphAlignment);
  mix(spec.viewportWidth);
  mix(spec.viewportHeight);
  mix(spec.hyphenationEnabled);
  mix(spec.embeddedStyle);
  mix(spec.imageRendering);
  mix(spec.focusReadingEnabled);
  if (spec.extraFontsKey() != 0) mix(spec.extraFontsKey());
  if (spec.furiganaEnabled && spec.rubyScale != ruby::HALF) mix(0x10000u + spec.rubyScale);
  if (spec.furiganaEnabled && spec.generatedRubyHidden) mix(0x20000u);
  return signature == 0 ? 1 : signature;
}

// The furigana byte of both section cache headers: 0 when furigana is off (its size then changes
// nothing), else half the ruby scale: 51, 64, 77 or 89 for 40, 50, 60 or 70 %, with the top bit
// set when generated ruby is hidden.
constexpr uint8_t furiganaCacheByte(const ReaderRenderSpec& spec) {
  if (!spec.furiganaEnabled) return 0;
  const auto half = static_cast<uint8_t>(std::max(1, spec.rubyScale >> 1));
  return spec.generatedRubyHidden ? static_cast<uint8_t>(half | 0x80) : half;
}
