#pragma once

#include <BufferedFile.h>
#include <EpdFontFamily.h>
#include <GfxRenderer.h>
#include <fontIds.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../RubyText.h"
#include "Block.h"
#include "BlockStyle.h"
#include "Epub/BookFontMap.h"
#include "Epub/FootnoteEntry.h"

// Represents a line of text on a page.
//
// All per-word data lives in ONE flat heap allocation (the arena) instead of
// six parallel vectors: a resident page holds ~25-30 of these blocks, and the
// vector-of-string layout cost ~250 throwing allocations per page load, which
// was the primary driver of heap fragmentation on the ESP32-C3.
//
// Arena layout, in order (4-byte alignment holds by construction: the arena base is
// allocator-aligned, source ranges come first, then the 32-bit array, and wordCount*4 keeps
// the 16-bit arrays even; RISC-V faults on unaligned multi-byte access):
//   SourceRange sourceRanges[wordCount]  chapter codepoint offsets, [start, end)
//   int32_t  wordFont[wordCount]       present only when fontsPresent (inline font-size)
//   uint16_t textOff[wordCount]        byte offset of word i's text in text[]
//   int16_t  xpos[wordCount]
//   uint16_t focusSplitX[wordCount]    present only when focusPresent
//   uint16_t displayOff[wordCount]     present only when displayPresent; NO_DISPLAY = none
//   uint8_t  styles[wordCount]
//   uint8_t  focusBoundary[wordCount]  present only when focusPresent
//   char     text[textBytes]           all words back to back, NUL-terminated
//   char     display[displayBytes]     present only when displayPresent, NUL-terminated
//
// Each word is stored NUL-terminated so render() can hand `text + textOff[i]`
// straight to C APIs (drawText) with no std::string materialization.
//
// Display text: complex-script words are stored a second time in the form
// layout measured them in, usually shaped glyph tokens (see
// GfxRenderer::resolveForDisplay), so a page turn draws exactly that without
// running the shaper. wordText() stays the logical text for dictionary lookup
// and text extraction. Absent entirely when no word on the line needs it.
//
// Focus split semantics (unchanged from the vector layout): boundary N > 0
// means the first N bytes of word i render bold, the remainder in the base
// style. N is bounded to 9 codepoints (<= 36 UTF-8 bytes) by the clamp in
// ParsedText::addWord. focusSplitX is the pre-computed pixel offset from the
// word start to the second visual run (bold prefix in RTL, regular suffix in LTR).
// Both arrays are omitted when no word on the line has a split.
class TextBlock final : public Block {
 public:
  // The unused high bit of the cached style byte carries clipping metadata.
  static constexpr uint8_t DISCRETIONARY_HYPHEN_FLAG = 0x80;
  struct SourceRange {
    uint32_t start = UINT32_MAX;
    uint32_t end = UINT32_MAX;
  };

  struct LinkSpan {
    char href[FOOTNOTE_HREF_LEN];
    uint16_t reference;  // the <a> element, to tell apart links with the same href
    int16_t x;
    int16_t width;
    int16_t topLift;
    bool note;  // a reference to a footnote
  };

  // The enlarged `::first-letter` of a drop cap paragraph, carried by that paragraph's FIRST
  // line only (cp == 0 on every other line). The letter was removed from the text flow at
  // layout time and the lines beside it were laid out clear of its column, so this is purely
  // what to draw and where: the block font's own glyph enlarged by a whole factor, its ink
  // box top at inkTop relative to the line's y.
  //
  // Sixteen bytes on every TextBlock, drop cap or not (~500 B across a resident page's ~30 lines).
  // A side table keyed by block would cost more than that in nodes and lookups, and the arena
  // is per-WORD -- this is per-line data with no word to hang it on.
  //
  // inkLeft/inkTop are the ink box's origin relative to the block's, resolved at layout time
  // against the same font metrics that positioned the words: RTL puts the column on the
  // trailing edge, and render() must not have to re-derive that (or re-measure the glyph).
  //
  // `style` is the FACE (bits 0-1: regular/bold/italic) of the word the letter was taken from,
  // so an italic chapter opening keeps its italic initial. Measuring and drawing must use the
  // same one, or the reserved column does not match the glyph that lands in it.
  struct DropCap {
    uint32_t cp = 0;
    // Punctuation the paragraph opens with, drawn at BODY size immediately left of the enlarged
    // letter. CSS says `::first-letter` covers the punctuation preceding the letter, and a
    // French chapter opens dialogue with an em dash; leaving it in the text flow would put it
    // after the initial, since the flow starts where the reserved column ends. 0 for none.
    uint32_t prefixCp = 0;
    int16_t inkLeft = 0;
    int16_t inkTop = 0;
    uint8_t scale = 0;
    uint8_t style = 0;
    // The letter and the paragraph's first word are one word ("T" + "HE"). Not so in "A man".
    bool opensWord = false;
    [[nodiscard]] bool present() const { return cp != 0 && scale > 0; }
  };

  // Decoration and sup/sub bits are dropped: an underlined or superscripted opening word must
  // not carry that into a letter drawn four lines tall and outside the text flow.
  static constexpr uint8_t DROP_CAP_STYLE_MASK = 0x03;

  // Ceiling on the glyph magnification, applied where the scale is CHOSEN and again where a
  // cached one is read back. A drop cap spans at most a few lines, so nothing legitimate comes
  // near this; it exists so a corrupt cache byte cannot hand the glyph scaler a factor
  // that paints over the page. drawCharUpscaled() rejects anything above it.
  static constexpr uint8_t MAX_DROP_CAP_SCALE = 16;

 private:
  struct RubyDrawInfo;
  // Pixels the line's baseline drops so its tallest sized word fits under the line top.
  int sizedWordDrop(const GfxRenderer& renderer, int fontId) const;
  void layoutRuby(const GfxRenderer& renderer, int fontId, int x, std::vector<RubyDrawInfo>& rubies) const;
  BlockStyle blockStyle;
  static constexpr uint16_t NO_DISPLAY = 0xFFFF;
  // Serialized flags byte.
  static constexpr uint8_t FLAG_FOCUS = 1;
  static constexpr uint8_t FLAG_FONTS = 2;         // per-word font ids (inline font-size)
  static constexpr uint8_t FLAG_DISPLAY = 4;       // upstream's bit 1; bit 1 was taken here
  static constexpr uint8_t FLAG_NO_GUIDELINE = 8;  // upstream's bit 2

  uint16_t numWords = 0;
  uint16_t paragraphStartWord = UINT16_MAX;  // Visual index of the paragraph's first logical word.
  uint16_t textBytes = 0;                    // total size of the text region, including NULs
  uint16_t displayBytes = 0;                 // total size of the display region, including NULs
  bool focusPresent = false;
  bool fontsPresent = false;  // per-word font ids from inline font-size (0 = block font)
  bool displayPresent = false;
  bool isValid = true;
  // The ONLY allocation: makeUniqueNoThrow, so OOM yields an invalid block
  // instead of abort() (bare new is not nothrow with -fno-exceptions).
  std::unique_ptr<uint8_t[]> arena;
  // Typed views into the arena, bound once after the arena is filled. All
  // 16-bit bases sit at even offsets, so direct dereference is alignment-safe.
  const SourceRange* sourceRanges = nullptr;
  const int32_t* wordFontArr = nullptr;  // null when !fontsPresent
  const uint16_t* textOffArr = nullptr;
  const int16_t* xposArr = nullptr;
  const uint16_t* focusSplitXArr = nullptr;  // null when !focusPresent
  const uint8_t* stylesArr = nullptr;
  const uint8_t* focusBoundaryArr = nullptr;  // null when !focusPresent
  const char* textArr = nullptr;
  std::vector<std::string> rubyTexts;
  // Layout-only metadata. ChapterHtmlSlimParser moves it into Page::links
  // immediately; cached TextBlocks therefore keep the same compact format.
  std::vector<LinkSpan> linkSpans;
  DropCap dropCap;

  TextBlock() = default;  // deserialize() fills the fields directly
  static size_t arenaSize(uint16_t wordCount, bool hasFocus, bool hasFonts, uint16_t textBytes, bool hasDisplay,
                          uint16_t displayBytes);
  void bindArenaPointers();
  // Valid when displayPresent: offsets precede styles, and display text follows logical text.
  const uint16_t* displayOffsets() const {
    return reinterpret_cast<const uint16_t*>(stylesArr - static_cast<size_t>(numWords) * sizeof(uint16_t));
  }
  const char* displayText() const { return textArr + textBytes; }

 public:
  // Flatten-on-construct: copies the layout-time vectors into the arena; the
  // vectors die with the caller. On arena OOM the block is empty and valid()
  // is false -- callers must check and fail the line instead of using it.
  // wordFonts: per-word font ids from inline font-size (0 = block font); empty = none on
  // this line (the common case -- no arena cost). When non-empty must match words.size().
  // displayWords is empty, or sized like words with "" for words that draw as is.
  explicit TextBlock(const std::vector<std::string>& words, const std::vector<int16_t>& wordXpos,
                     const std::vector<EpdFontFamily::Style>& wordStyles, const std::vector<uint8_t>& focusBoundary,
                     const std::vector<uint16_t>& focusSplitX, const BlockStyle& blockStyle = BlockStyle(),
                     std::vector<std::string> rubyTexts = {}, const std::vector<int32_t>& wordFonts = {},
                     std::vector<LinkSpan> linkSpans = {}, const std::vector<SourceRange>& ranges = {},
                     uint16_t paragraphStartWord = UINT16_MAX, const std::vector<std::string>& displayWords = {});
  ~TextBlock() override = default;
  TextBlock(const TextBlock&) = delete;
  TextBlock& operator=(const TextBlock&) = delete;

  void setBlockStyle(const BlockStyle& blockStyle) { this->blockStyle = blockStyle; }
  const BlockStyle& getBlockStyle() const { return blockStyle; }
  bool isEmpty() override { return numWords == 0; }
  bool valid() const { return isValid; }
  uint16_t wordCount() const { return numWords; }
  bool startsParagraph() const { return paragraphStartWord != UINT16_MAX; }
  // NUL-terminated by construction; safe to pass to C APIs directly.
  const char* wordText(const uint16_t i) const { return textArr + textOffArr[i]; }
  // The form layout measured word i in (GfxRenderer::resolveForDisplay), or
  // nullptr when it measured wordText(i) and needs no stored form, or layout
  // dropped a form that measured differently.
  const char* displayForm(const uint16_t i) const {
    if (!displayPresent) return nullptr;
    const uint16_t offset = displayOffsets()[i];
    return offset != NO_DISPLAY ? displayText() + offset : nullptr;
  }
  // Word i as layout measured it, for measuring and drawing. A focus boundary
  // indexes the logical text: ParsedText never splits a word that has a
  // display form, but a corrupt cache could pair them.
  GfxRenderer::LaidOutText laidOutWord(const uint16_t i) const {
    return {wordText(i), focusBoundary(i) > 0 ? nullptr : displayForm(i)};
  }
  uint16_t wordTextLen(const uint16_t i) const {
    const uint16_t end = (i + 1 < numWords) ? textOffArr[i + 1] : textBytes;
    return end - textOffArr[i] - 1;  // exclude the NUL
  }
  SourceRange wordSourceRange(const uint16_t i) const { return sourceRanges[i]; }
  bool wordStartsParagraph(const uint16_t i) const { return i == paragraphStartWord; }
  int16_t wordXpos(const uint16_t i) const { return xposArr[i]; }
  EpdFontFamily::Style wordStyle(const uint16_t i) const {
    return static_cast<EpdFontFamily::Style>(stylesArr[i] & ~DISCRETIONARY_HYPHEN_FLAG);
  }
  bool wordHasDiscretionaryHyphen(const uint16_t i) const { return (stylesArr[i] & DISCRETIONARY_HYPHEN_FLAG) != 0; }
  bool hasWordFonts() const { return fontsPresent; }
  // Per-word font slot. It is a tagged value, and has been since it carried "0 = the block's
  // font": a NEGATIVE value inside the scale-tag range is not a font id at all but a 256-based
  // bitmap scale for the block's own font, used where no resident size can serve the ask (a
  // single-size SD-card reader font has no ladder to snap to). Reusing the slot keeps the whole
  // per-word pipeline -- arena, serialization, per-line slicing -- untouched; a parallel array
  // would have to stay in lockstep with words[] across eighteen separate edit sites.
  static constexpr int32_t MIN_WORD_SCALE_TAG = -512;  // 2x
  static constexpr int32_t MAX_WORD_SCALE_TAG = -32;   // 1/8
  static constexpr uint16_t WORD_SCALE_ONE = 256;
  static bool isWordScaleTag(const int32_t slot) { return slot >= MIN_WORD_SCALE_TAG && slot <= MAX_WORD_SCALE_TAG; }
  // Font ids are hashes; none may land in the tag range or a real font would decode as a scale.
  static_assert(!(NOTOSERIF_12_FONT_ID >= -512 && NOTOSERIF_12_FONT_ID <= -32), "font id in scale-tag range");
  static_assert(!(NOTOSERIF_14_FONT_ID >= -512 && NOTOSERIF_14_FONT_ID <= -32), "font id in scale-tag range");
  static_assert(!(NOTOSERIF_16_FONT_ID >= -512 && NOTOSERIF_16_FONT_ID <= -32), "font id in scale-tag range");
  static_assert(!(NOTOSERIF_18_FONT_ID >= -512 && NOTOSERIF_18_FONT_ID <= -32), "font id in scale-tag range");
  static_assert(!(UI_10_FONT_ID >= -512 && UI_10_FONT_ID <= -32), "font id in scale-tag range");
  static_assert(!(UI_12_FONT_ID >= -512 && UI_12_FONT_ID <= -32), "font id in scale-tag range");
  static_assert(!(SMALL_FONT_ID >= -512 && SMALL_FONT_ID <= -32), "font id in scale-tag range");

  // A publisher family and a size together (a sized span in a book font): bits 0-9 hold the
  // 256-based scale, bits 10-14 the bookfonts slot, below FAMILY_SCALE_TAG_BASE.
  static constexpr int32_t FAMILY_SCALE_TAG_BASE = -(1 << 24);
  static int32_t familyScaleTag(const uint8_t familySlot, const uint16_t scale) {
    return FAMILY_SCALE_TAG_BASE - (static_cast<int32_t>(familySlot) << 10) - scale;
  }
  static bool isFamilyScaleTag(const int32_t slot) {
    return slot <= FAMILY_SCALE_TAG_BASE - 32 && slot > FAMILY_SCALE_TAG_BASE - (32 << 10);
  }
  // A font id from a hash, kept clear of 0 and of the tag ranges, where it would decode as a size.
  static int wordFontId(const uint32_t hash) {
    const int id = static_cast<int>(hash);
    return id == 0 || (id < 0 && id >= FAMILY_SCALE_TAG_BASE - (32 << 10)) ? static_cast<int>(hash ^ 0x40000000u) : id;
  }
  // The font a raw slot names; 0 = the block's font.
  static int fontOfSlot(const int32_t slot) {
    if (isWordScaleTag(slot)) return 0;
    if (isFamilyScaleTag(slot))
      return bookfonts::fontIdForSlot(static_cast<uint8_t>((FAMILY_SCALE_TAG_BASE - slot) >> 10));
    return slot;
  }
  // The bitmap scale a raw slot names; 256 = unscaled.
  static uint16_t scaleOfSlot(const int32_t slot) {
    if (isWordScaleTag(slot)) return static_cast<uint16_t>(-slot);
    if (isFamilyScaleTag(slot)) return static_cast<uint16_t>((FAMILY_SCALE_TAG_BASE - slot) & 1023);
    return WORD_SCALE_ONE;
  }

  // Per-word font override; 0 = the block's font (also for blocks without the array, and for a
  // word carrying a scale tag instead of an id).
  int32_t wordFont(const uint16_t i) const { return fontOfSlot(fontsPresent ? wordFontArr[i] : 0); }
  // The raw slot: a font id, a scale tag (isWordScaleTag) or 0 for the block's font.
  int32_t wordFontSlot(const uint16_t i) const { return fontsPresent ? wordFontArr[i] : 0; }
  // 256 = unscaled. Only ever non-256 when the slot carries a tag.
  uint16_t wordFontScale(const uint16_t i) const { return scaleOfSlot(fontsPresent ? wordFontArr[i] : 0); }
  uint8_t focusBoundary(const uint16_t i) const { return focusPresent ? focusBoundaryArr[i] : 0; }
  uint16_t focusSplitX(const uint16_t i) const { return focusPresent ? focusSplitXArr[i] : 0; }
  bool hasRuby() const;
  // A line as render() draws it. suppressRuby as for render().
  struct LinePlacement {
    int fontId;    // the block's font
    int ascender;  // of that font
    int x;
    int y;  // top of the line box its words stand in, below the ruby and the room for enlarged words
  };
  LinePlacement linePlacement(const GfxRenderer& renderer, int baseFontId, int x, int y, bool suppressRuby) const;
  // Offset from the line top to its reading guideline; 0 for a line that has none: headings, tables, blank
  // lines and white-on-black text.
  int guidelineOffset(const GfxRenderer& renderer, int baseFontId, bool suppressRuby) const;
  // Where render() draws a word, for callers that need its position without drawing the line.
  struct WordPlacement {
    int16_t x;
    int16_t y;  // LinePlacement::y
    int fontId;
    uint16_t scale;  // WORD_SCALE_ONE = unscaled
    int16_t top;     // y for the word's own size, which puts it on the line's baseline
  };
  WordPlacement wordPlacement(const GfxRenderer& renderer, const LinePlacement& line, uint16_t i) const;
  void wordPlacements(const GfxRenderer& renderer, int baseFontId, int x, int y, bool suppressRuby,
                      std::vector<WordPlacement>& out) const;
  // The width drawWord() covers.
  int wordWidth(const GfxRenderer& renderer, const WordPlacement& at, uint16_t i) const;
  // The word's text alone, as render() draws it: no ruby, no underline.
  void drawWord(const GfxRenderer& renderer, const LinePlacement& line, const WordPlacement& at, uint16_t i,
                bool black) const;
  // Room above the line for its ruby; `scale` is the ruby scale (see RubySize.h).
  int getRubyShift(int ascender, uint16_t scale) const { return hasRuby() ? ruby::part(ascender, scale) : 0; }
  const std::vector<std::string>& getRubyTexts() const { return rubyTexts; }
  std::vector<LinkSpan> takeLinkSpans() { return std::move(linkSpans); }
  void setDropCap(const DropCap& value) { dropCap = value; }
  const DropCap& getDropCap() const { return dropCap; }
  // Whether the drop cap letter is the start of word i, which wordText(i) lacks.
  bool dropCapOpensWord(const uint16_t i) const {
    return dropCap.present() && dropCap.opensWord && wordStartsParagraph(i);
  }
  // The word that comes first in the book among those `counts` accepts, or -1. Words are stored in visual order, so
  // in right-to-left text it is not word 0.
  int firstWordInText(bool (*counts)(const char* text)) const;
  // The drop cap with its opening mark, as it goes in front of word i, the first word of the line.
  std::string dropCapTextBefore(uint16_t i) const;

  // suppressRuby: the per-book Furigana toggle. Kept as a render-time flag (not a layout one)
  // so flipping it needs no section rebuild -- the ruby strings stay in the block either way.
  // baseFontId is the reader's font; a block with a CSS font-size draws with
  // BlockStyle::resolveFontId(baseFontId), the same id it was measured with.
  void render(const GfxRenderer& renderer, int baseFontId, int x, int y, bool suppressRuby = false) const;
  BlockType getType() override { return TEXT_BLOCK; }
  bool serialize(serialization::BufferedFileWriter& file) const;
  static std::unique_ptr<TextBlock> deserialize(HalFile& file, bool* lowMemory = nullptr);
};
