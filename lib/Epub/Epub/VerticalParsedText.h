#pragma once

#include <EpdFontFamily.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "BookFontMap.h"
#include "FootnoteEntry.h"
#include "ListMarkers.h"

class GfxRenderer;

// --- Shared cell metrics -------------------------------------------------------------------
// Layout and drawing MUST agree on every one of these -- the layout paginates with them, the
// draw positions ink with them -- or the mismatch accumulates down a column and the last row
// lands on the status bar. They live here, not in either caller, so there is one definition.

// A glyph's ink box relative to its origin, as GfxRenderer::getGlyphMetrics reports it: `top` is
// the ink top ABOVE the baseline, `left` the left side bearing. Bundled because vertical layout
// probes glyph ink constantly and four out-params per call buried the geometry in boilerplate.
struct GlyphInk {
  int left = 0;
  int width = 0;
  int top = 0;
  int height = 0;
};
// False when the font has no such glyph (or it is blank), in which case `out` is untouched --
// every caller has a metrics-free fallback, since an SD font may not be resident yet.
bool measureGlyphInk(const GfxRenderer& renderer, int fontId, uint32_t cp, uint8_t style, GlyphInk* out);

// The kihon-hanmen cell: one em, measured as the advance of the reference full-width glyph 漢
// (advanceY would include interline spacing on Latin-oriented fonts). JLREQ sets solid, so the
// cell IS the em -- inter-character air comes from the line-gap setting, never from padding here.
// Falls back to the line height when the font has no such advance.
// `measured` (optional) reports whether the font answered: a caller that caches the result must
// only cache a measured one, or a probe against a not-yet-resident SD font freezes its fallback in.
int verticalCellPx(const GfxRenderer& renderer, int fontId, bool* measured = nullptr);

// The gap a grid-adjacent pair of full-width characters leaves between their ink boxes, measured
// as the reference glyph's unused cell height. Used wherever something off-grid (a rotated Latin
// run, a bracket, an ellipsis) must clear the character after it: matching this keeps that
// spacing indistinguishable from the surrounding text instead of inventing a fraction of a cell.
int verticalNominalInkGapPx(const GfxRenderer& renderer, int fontId, int cellPx, bool* measured = nullptr);

// Where a glyph's baseline sits inside its cell, measured down from the cell's top: the offset
// that centres the reference CJK glyph's ink box (中 -- full-width, even bearings, the same
// reference the tate-chu-yoko centring uses). Falls back to the font ascender when metrics are
// unavailable, e.g. an SD font not yet resident.
int verticalCellBaselineOffset(const GfxRenderer& renderer, int fontId, int cellPx, bool* measured = nullptr);

struct VerticalGlyph;
// A glyph's cell at the size it is set at, given the body text's cell.
int glyphCellPx(const VerticalGlyph& g, int bodyCellPx);

// A single positioned glyph cell within a vertically-laid-out page.
// `paragraphIndex` + `byteOffset` identify exactly where this character
// came from in the source text -- this is the hook point for phase 2
// (tap-to-select word lookup against jisho.org): given a tap at logical
// (x, y), find the nearest VerticalGlyph, then walk byteOffset backwards/
// forwards to find word boundaries before firing off a lookup.
struct VerticalGlyph {
  // How this glyph is drawn in vertical layout:
  //   Upright          - normal CJK/kana, drawn at the baseline anchor (x,y).
  //   RotatedRun       - sideways Latin/number run rotated 90° CCW; x,y is the
  //                      rotation baseline anchor; rotatedRunText holds text.
  //   UprightRun       - short upright inline run (e.g. 2-digit tate-chu-yoko)
  //                      drawn unrotated; x,y is the baseline anchor.
  //   RotatedPunct     - a single bracket/dash rotated 90° CCW and aligned in
  //                      its cell using glyph metrics; x,y is the cell top-left
  //                      and codepoint holds the character.
  //   ListMarker       - the number or bullet of a list item, upright and centred
  //                      in one cell; x,y is the cell top-left, the text pool
  //                      holds it and codepoint is 0. Not part of the book's
  //                      text: whatever reads or counts text leaves it out.
  enum RenderKind : uint8_t {
    Upright = 0,
    RotatedRun = 1,
    RotatedPunct = 2,
    // 3 is unused; the values are saved in the page records.
    UprightRun = 4,
    ListMarker = 5
  };

  // Packed to 20 bytes: every page buffer, page read and lookup copy holds hundreds of
  // these. The on-disk record is unchanged; visitGlyphFields() in VerticalSection.cpp widens the
  // fields when writing and narrows them when reading.
  uint32_t codepoint : 21 = 0;  // up to U+10FFFF
  uint32_t style : 7 = 0;       // EpdFontFamily::Style flags (BOLD, ITALIC, etc.)
  uint32_t renderKind : 3 = Upright;
  uint32_t emphasis : 1 = 0;         // text-emphasis (sesame dots beside character)
  uint32_t paragraphIndex : 12 = 0;  // counted within one streamed batch, a few hundred characters
  uint32_t linkId : 8 = 0;           // the VerticalPageLink of the owning page this belongs to; 0 = none
  // CSS font-family as a bookfonts slot: 0 = the layout's font, else a publisher family.
  uint32_t fontSlot : 5 = 0;
  // CSS font-size in eighths of the body size (8 = as is), snapped as horizontal text snaps it
  // (fontScaleTagForScale). 0 reads as 8.
  uint32_t scale8 : 6 = 8;
  // Opening bracket starting its column: set flush to the line head (tentsuki), the half em
  // before it deleted. Decided in layout, which knows where columns start (indents included).
  uint32_t lineHeadFlush : 1 = 0;
  uint32_t byteOffset : 16 = 0;  // UTF-8 byte offset into that paragraph's text
  // The low bits of the glyph's text offset (its first character's place in the chapter, see
  // TextExtractor::visibleTextOffset). textOffsetNear() gives the whole offset back.
  static constexpr int TEXT_OFFSET_BITS = 16;
  uint32_t textOffsetLow : TEXT_OFFSET_BITS = 0;
  uint16_t x = 0;  // logical screen-space draw position
  uint16_t y = 0;  // logical screen-space draw position
  // Index into the owning VerticalPage's texts pool: the run string for
  // RotatedRun/UprightRun glyphs, the furigana/ruby annotation (UTF-8) for
  // every other kind. NO_TEXT = none. An id instead of inline std::strings
  // keeps the glyph a small POD -- two always-present strings cost ~48
  // bytes per glyph even when empty, tripling every page buffer, reserve and
  // grow-copy on the heap-tight X3. The id travels WITH the glyph through
  // oikomi moves and drop paths, so there is no side table to desync.
  static constexpr uint16_t NO_TEXT = 0xFFFF;
  uint16_t textId = NO_TEXT;
  // Layout caps both at MAX_GRID_CELLS (see VerticalParsedText::layoutPages()).
  uint8_t column = 0;  // 0 = rightmost column on the page
  uint8_t row = 0;     // 0 = topmost cell in the column
  static constexpr uint16_t MAX_GRID_CELLS = std::numeric_limits<uint8_t>::max();
};
static_assert(sizeof(VerticalGlyph) == 20, "VerticalGlyph packing");
static_assert(VerticalGlyph::ListMarker < (1u << 3), "renderKind bit-field too narrow");
static_assert((EpdFontFamily::RUBY_CONTINUE << 1) - 1 < (1u << 7), "style bit-field too narrow");
// The offset with these low bits that is at most TEXT_OFFSET_BACK below `near`, where the glyph before ends.
// A glyph starts there or later, and less than 65536 - TEXT_OFFSET_BACK codepoints after it: what lies between
// two glyphs (spaces, ruby text, text that the book's CSS hides) is shorter.
inline constexpr uint32_t TEXT_OFFSET_BACK = 256;
inline uint32_t textOffsetNear(const uint32_t low, const uint32_t near) {
  constexpr uint32_t RANGE = 1u << VerticalGlyph::TEXT_OFFSET_BITS;
  const uint32_t from = near > TEXT_OFFSET_BACK ? near - TEXT_OFFSET_BACK : 0;
  uint32_t offset = (from & ~(RANGE - 1)) | low;
  if (offset < from) offset += RANGE;
  return offset;
}

// One screen's worth of vertically laid out text, ready to hand to
// VerticalTextBlock::render(). Glyph records are fixed-size; the variable-length
// ruby/run strings live in the page's texts pool (length-prefixed on disk, after
// the glyph array -- see VerticalSection's writePage/readPage).
// Pixel-space border rectangle for a boxed (kakomi) block on this page, in the same logical
// coordinate space as VerticalGlyph::x/y (the renderer adds its offsets identically).
struct VerticalBoxRect {
  // `edges` says which border lines to DRAW (a kakomi box has all four; a .k-solid-top
  // separator only TOP) plus extension flags: a box spanning a page boundary renders
  // HALF-OPEN, like print typesetting -- the open side omits its vertical line and runs the
  // horizontal lines through to the screen edge (tategaki flows right-to-left, so "continues
  // to next page" = open LEFT edge, and a continuation page comes in from the RIGHT edge).
  static constexpr uint8_t DRAW_TOP = 1 << 0;
  static constexpr uint8_t DRAW_RIGHT = 1 << 1;
  static constexpr uint8_t DRAW_BOTTOM = 1 << 2;
  static constexpr uint8_t DRAW_LEFT = 1 << 3;
  static constexpr uint8_t EXTEND_LEFT = 1 << 4;   // horizontal lines run to the left screen edge
  static constexpr uint8_t EXTEND_RIGHT = 1 << 5;  // horizontal lines run to the right screen edge
  int16_t x = 0;
  int16_t y = 0;
  int16_t w = 0;
  int16_t h = 0;
  uint8_t edges = 0;
};

// Distilled block-level layout parameters for the vertical engine (from CSS via
// CssParser::collectVerticalStyles; plain floats here to avoid a CssParser include).
struct VerticalBlockParams {
  float startEm = 0;         // every column of the block starts this many cells down
  float beforeEm = 0;        // extra gap before the block's first column
  float afterEm = 0;         // extra gap after the block's last column
  float hangEm = 0;          // hanging indent: wrapped (non-paragraph-start) columns start this much lower
  bool alignCenter = false;  // each column centred along its length
  bool alignEnd = false;     // each column ends at the foot
  enum class BlockAlign : uint8_t { None, Center, End };
  BlockAlign blockAlign = BlockAlign::None;  // the block as a whole, its columns starting together
  uint8_t borderEdges = 0;                   // CSS physical TOP/RIGHT/BOTTOM/LEFT bits (match DRAW_* order)
  [[nodiscard]] bool aligns() const { return alignCenter || alignEnd || blockAlign != BlockAlign::None; }
  [[nodiscard]] bool any() const {
    return startEm > 0 || beforeEm > 0 || afterEm > 0 || hangEm > 0 || aligns() || borderEdges != 0;
  }
};

// Joins a nested styled element's params to its block's: indents add up as nested margins do, and
// the border edges and gaps combine.
inline void mergeBlockParams(VerticalBlockParams& into, const VerticalBlockParams& nested) {
  into.startEm += nested.startEm;
  into.beforeEm = std::max(into.beforeEm, nested.beforeEm);
  into.afterEm = std::max(into.afterEm, nested.afterEm);
  if (nested.hangEm > 0) into.hangEm = nested.hangEm;
  if (nested.alignCenter || nested.alignEnd) {  // the inner text-align wins, as in CSS
    into.alignCenter = nested.alignCenter;
    into.alignEnd = nested.alignEnd;
  }
  if (nested.blockAlign != VerticalBlockParams::BlockAlign::None) into.blockAlign = nested.blockAlign;
  into.borderEdges = static_cast<uint8_t>(into.borderEdges | nested.borderEdges);
}

// A link inside the book with text on this page.
struct VerticalPageLink {
  uint8_t id = 0;          // VerticalGlyph::linkId of its characters
  bool continued = false;  // it started on an earlier page, whose record lists it
  FootnoteEntry entry;
};

struct VerticalPage {
  // Codepoint index, within the chapter's visible character data, of this page's first
  // character -- the vertical counterpart of Page::visibleTextOffset, counted by the same rule
  // so the two are directly comparable. This is what makes a vertical/horizontal switch land on
  // the page holding the same sentence rather than on a proportional guess.
  uint32_t visibleTextOffset = 0;
  // Where the next page's text starts, read with the page and not saved in it. UINT32_MAX when not known.
  uint32_t nextPageTextOffset = UINT32_MAX;
  std::vector<VerticalGlyph> glyphs;
  std::vector<VerticalBoxRect> boxes;
  std::vector<VerticalPageLink> links;
  // Variable-length glyph texts (ruby annotations, rotated/upright run strings), referenced
  // by VerticalGlyph::textId. Pooled per page so the glyph array stays fixed-size POD.
  std::vector<std::string> texts;
  const char* glyphText(const VerticalGlyph& g) const { return g.textId < texts.size() ? texts[g.textId].c_str() : ""; }
  const std::string& glyphTextStr(const VerticalGlyph& g) const {
    static const std::string kEmpty;
    return g.textId < texts.size() ? texts[g.textId] : kEmpty;
  }
  // Appends `s` to the pool and returns its id; NO_TEXT for an empty string or a full pool.
  uint16_t internText(std::string s) {
    if (s.empty() || texts.size() >= VerticalGlyph::NO_TEXT) return VerticalGlyph::NO_TEXT;
    texts.push_back(std::move(s));
    return static_cast<uint16_t>(texts.size() - 1);
  }
  uint16_t columnCount = 0;
  uint16_t rowsPerColumn = 0;
  // If non-empty, this page is an image page — render the image instead of glyphs.
  std::string imagePath;
  // Book-internal href the image was extracted from. Kept so a render can re-extract when
  // imagePath is missing: the build extracts eagerly, and that extraction needs one contiguous
  // 32KB inflate window at the exact moment the layout has the heap at its tightest (measured
  // 11.7KB free / 10.7KB largest block on a dense vertical chapter). Without the href, a failure
  // there was permanent — the layout persisted pointing at a file that no longer existed and
  // nothing could ever recreate it. A render has the heap back (~95KB), so it can simply retry.
  std::string imageSrcPath;
  int16_t imageWidth = 0;
  int16_t imageHeight = 0;
  bool imageRotated = false;  // true = landscape image rotated 90° CW to fill portrait screen
  bool isImagePage() const { return !imagePath.empty(); }
  // Back to an empty page, keeping the vectors' capacity so the next page fills without allocating.
  void clearKeepingCapacity() {
    auto g = std::move(glyphs);
    auto b = std::move(boxes);
    auto t = std::move(texts);
    *this = VerticalPage{};
    g.clear();
    b.clear();
    t.clear();
    glyphs = std::move(g);
    boxes = std::move(b);
    texts = std::move(t);
  }
};

// Lays out one or more paragraphs of Japanese (or any CJK) text into
// right-to-left, top-to-bottom columns, following simplified kinsoku shori
// rules (see Kinsoku.h) and batching embedded Latin/number runs into
// sideways-rotated blocks.
//
// Deliberately does NOT attempt word-wrap, hyphenation, or the
// Knuth-Plass-style "badness" minimization that ParsedText uses for
// horizontal Latin script -- none of that applies to CJK text, where the
// unit of layout is the individual character, not the word. This makes the
// vertical engine considerably simpler than ParsedText despite doing a
// conceptually similar job.
//
// v1 scope / known limitations (see docs/vertical-text-design.md):
//   - Operates on plain paragraph text; does not currently consume
//     per-run bold/italic/underline styling or inline images.
//   - Punctuation (、 。 etc.) is shifted toward the upper-right of its cell
//     for tategaki, but the offset is an approximation (half cellPx).
class VerticalParsedText {
 public:
  VerticalParsedText(const GfxRenderer& renderer, int fontId, uint16_t viewportWidth, uint16_t viewportHeight);

  // Adds one paragraph's worth of text (UTF-8). Call once per <p> (or
  // equivalent block) in source order; paragraphIndex is just this call's
  // ordinal position and is what VerticalGlyph::paragraphIndex refers back
  // to, so the caller is responsible for keeping its own paragraph-index
  // -> original-text mapping if it needs to resolve lookups later.
  void addParagraph(const std::string& utf8Text);

  // A single run of base text optionally annotated with ruby (furigana).
  // For <ruby>漢<rt>かん</rt>字<rt>じ</rt></ruby>, this produces two
  // RubyRun entries: {"漢", "かん"} and {"字", "じ"}.
  // Unannotated text has empty ruby.
  struct RubyRun {
    std::string baseText;
    std::string rubyText;
    uint8_t style = 0;
    bool emphasis = false;
    // Codepoint index, within the chapter's visible character data, of this run's FIRST base
    // character. Counted by the extractor over the same rule the horizontal parser uses
    // (VisibleTextUtils::isNonVisibleElement), so the number means the same thing in both
    // layouts -- that shared meaning is the whole point: it is what lets a reading position
    // survive a vertical/horizontal switch. See VerticalPage::visibleTextOffset.
    uint32_t visibleTextOffset = 0;
    // The book's text-indent (CSS) for a paragraph that starts in this run, in quarter ems.
    uint8_t indentQuarters = 0;
    // CSS font-size in eighths of the body size; see VerticalGlyph::scale8.
    uint8_t scale8 = 8;
    uint8_t fontSlot = 0;  // see VerticalGlyph::fontSlot
    uint8_t linkId = 0;    // see VerticalGlyph::linkId
    uint8_t listRows = 0;  // cells the columns of a list item or a table row start further down
    // A list item's marker, a run of its own before the item's text: without text, and at the offset of
    // the text after it. Its text starts listRows down, the marker listMarkerRows() above that.
    ListMarker marker{};
    // False for a gaiji's replacement, which is not the book's text: its characters all take the offset of
    // the text after it.
    bool textCounted = true;
    // Text that the book's CSS hides lies before this run. A sideways word or a number ends there: its glyph holds
    // the offset of its first character only.
    bool afterHidden = false;
  };
  // Cells a marker takes along the column: a number or letter keeps an empty one after it, or it would read
  // as one with a letter or digit that starts the text.
  // A CJK marker has a cell for each character and the empty one after them.
  static uint8_t listMarkerRows(const ListMarker& marker) {
    if (!marker.visible()) return 0;
    if (marker.isCjk()) return static_cast<uint8_t>(marker.characterCount() + 1);
    return marker.isLetterOrNumber() ? 2 : 1;
  }

  // continuesPreviousParagraph: pass true when this call carries the NEXT CHUNK of a paragraph
  // whose earlier chunks were already added (VerticalSection chunks large paragraphs to bound
  // stream_ memory) -- no paragraph break is recorded, so after an intervening flush/reset the
  // text continues seamlessly mid-column. Pass false (default) for a genuinely new paragraph so
  // layoutPages() forces the fresh column even when a batch boundary lands exactly here (the
  // old code recorded a break either way and then unconditionally skipped the batch's first
  // break, silently merging a real paragraph into the previous one's column whenever a flush
  // coincided with a paragraph boundary -- always the case right after an inline image).
  void addAnnotatedParagraph(const std::vector<RubyRun>& runs, bool continuesPreviousParagraph = false);

  // Called for a page as soon as it's confirmed safe to write -- i.e. one page has already been
  // completed after it, so the "oikomi" pull-back check (which only ever looks at the single most
  // recently completed page) can no longer touch it. ctx is caller-supplied context.
  // The callback may complete the page's links; the layout reuses its buffers once it returns.
  using PageReadyCallback = void (*)(void* ctx, VerticalPage& page);

  // Runs the column-fill layout algorithm over everything added since the last layoutPages() call
  // (i.e. since construction, or since the most recent call) and returns one VerticalPage per
  // screen's worth of content.
  //
  // When onPageReady is non-null, completed pages are streamed out through it as soon as they're
  // safe to detach (see PageReadyCallback), rather than all being held in the returned vector for
  // the whole call -- confirmed on a real device as a real peak-memory problem: for a large batch
  // (several pages), every page's glyph buffer (13KB+ each) stayed resident simultaneously until
  // the whole function returned, on top of the stream_ buffer still being alive at the same time.
  // With a callback, at most ~2 pages' worth of glyph buffers are ever resident at once.
  //
  // isFinalFlush controls what happens to the trailing, possibly-not-yet-full page (the one still
  // being filled when this call's input runs out):
  //   - true (the default -- correct for a one-shot "lay out this whole chapter" caller, and the
  //     only behavior this function had before batched callers existed): the trailing page is
  //     finalized as-is and included in the return value, exactly as before.
  //   - false: a caller that's batching a long chapter across MULTIPLE layoutPages() calls (to
  //     bound peak memory -- see LayoutPageSink::onParagraph()/flushText() in VerticalSection.cpp)
  //     passes false for every call except the chapter's true last one. The trailing page is then
  //     held internally (NOT returned/streamed) and CONTINUED by the next layoutPages() call
  //     instead of being finalized early. Without this, a batch boundary landing mid-page (which,
  //     with a small enough batch size, is the common case) would finalize a page that's only
  //     partially filled and start a fresh one for the remainder -- confirmed on a real device via
  //     screenshot as pages missing their left-hand columns, i.e. never actually cut short in the
  //     source, just artificially split into two half-empty pages by the batch boundary.
  // The return value only contains page(s) actually finalized by this call (0-2: the trailing page
  // from the PREVIOUS call if it just got completed by this call's input, plus this call's own
  // trailing page if isFinalFlush) -- callers must still write those, same as before.
  std::vector<VerticalPage> layoutPages(void* ctx = nullptr, PageReadyCallback onPageReady = nullptr,
                                        bool isFinalFlush = true);

  // Hands a written page back so its buffers serve the next page (see recycledPage_). Keeps the
  // larger of the two when one is already held.
  void recyclePage(VerticalPage&& page) {
    if (page.glyphs.capacity() > recycledPage_.glyphs.capacity()) recycledPage_ = std::move(page);
  }
  // Frees the held buffers, for a caller about to need one large block (an image extraction).
  void releaseRecycledPage() { recycledPage_ = VerticalPage{}; }

  // Detach and return the in-progress page (the one held across isFinalFlush=false calls) so a
  // caller can splice a standalone page -- an image -- into the page sequence in document order.
  // Returns false (and emits nothing) when there is no pending page or it has no glyphs, so an
  // image at a chapter/batch start never produces a spurious blank page. Deliberately NOT the
  // same as a layoutPages(isFinalFlush=true) call: that path also resets anyPageEverProduced_
  // (end-of-chapter bookkeeping), which mid-chapter would let a later genuinely-final flush emit
  // a stray blank page in image-heavy chapters. Call only after the pending stream is laid out
  // (i.e. right after a layoutPages() call / when pendingCount() == 0).
  bool finalizePendingPage(VerticalPage& out);

  // Column-to-column gap in pixels, added on top of the character cell
  // size when advancing to a new column. Mirrors the role
  // SETTINGS.lineCompression plays for horizontal text; exposed as a
  // setter so EpubReaderActivity can wire it to a reader setting instead
  // of a hardcoded constant.
  // Also clears oom_: that flag means "the reallocation attempted right then didn't fit", not
  // "this chapter is unbuildable" -- latching it across batches would silently truncate every
  // batch after the first transient low-memory moment, for the rest of the chapter.
  void reset() {
    // Carry box markers sitting exactly at the batch boundary into the next batch: they were
    // recorded for content that hasn't been added yet, so the layout loop (idx < stream size)
    // never visited them. layoutPages() re-records a carried marker at index 0.
    boxStartCarry_ =
        boxStartCarry_ || (!boxStartsBeforeIndex_.empty() && boxStartsBeforeIndex_.back() == stream_.size());
    boxEndCarry_ = boxEndCarry_ || (!boxEndsBeforeIndex_.empty() && boxEndsBeforeIndex_.back() == stream_.size());
    stream_.clear();
    rubyPool_.clear();
    paragraphBreaksBeforeIndex_.clear();
    boxStartsBeforeIndex_.clear();
    boxEndsBeforeIndex_.clear();
    // blockParamsQueue_ is NOT cleared: entries are consumed by the layout loop in marker
    // order, and a carried start marker still owns its queued params.
    oom_ = false;
    // The decode scratch serves one batch; between batches the heap belongs to the page writes.
    std::vector<size_t>().swap(scratchOffsets_);
    std::vector<uint32_t>().swap(scratchCps_);
    std::vector<uint32_t>().swap(scratchCpIndex_);
    std::vector<size_t>().swap(scratchBreaks_);
    std::vector<uint32_t>().swap(scratchRuby_);
  }
  // Styled-block boundaries, called by the extraction sink in stream order. A styled block wraps
  // whole columns: the layout forces a column break at each boundary, applies the params to its
  // columns (start offset, hanging indent, centering), and records a border rect per page when
  // borderEdges is set; a block spanning pages gets one rect on each page.
  void markBlockStart(const VerticalBlockParams& params) {
    boxStartsBeforeIndex_.push_back(stream_.size());
    blockParamsQueue_.push_back(params);
    blockOpen_ = true;
  }
  // Replaces the params of the open block, still queued because it has no text yet: a nested
  // styled element merged into it, or that merge undone when the element closed empty.
  // ponytail: one block at a time, so two bordered blocks nested draw one after the other rather
  // than one inside the other; that needs a block stack here, if a book ever needs it.
  void setOpenBlockParams(const VerticalBlockParams& params) {
    if (!blockOpen_ || blockParamsQueue_.empty()) return;
    blockParamsQueue_.back() = params;
  }
  bool blockOpen() const { return blockOpen_; }
  void markBlockEnd() {
    // A block that holds no text (a figure with only a page image) ends where it starts. The
    // layout loop reads ends before starts at one index, so it would open the block and never
    // close it, and every later block start -- a bordered box included -- would be ignored.
    const bool startHere = !boxStartsBeforeIndex_.empty() && boxStartsBeforeIndex_.back() == stream_.size();
    const bool startCarried = boxStartsBeforeIndex_.empty() && boxStartCarry_ && stream_.empty();
    if (blockOpen_ && (startHere || startCarried)) {
      if (startHere) boxStartsBeforeIndex_.pop_back();
      boxStartCarry_ = false;
      if (!blockParamsQueue_.empty()) blockParamsQueue_.pop_back();
      blockOpen_ = false;
      return;
    }
    boxEndsBeforeIndex_.push_back(stream_.size());
    blockOpen_ = false;
  }
  // Whether ANY char/glyph was dropped for lack of heap across the whole build. Unlike oom_
  // this is never cleared by reset(): the section build reads it at the end, because a build
  // that dropped content produced sparse pages and must not be persisted as a VALID cache --
  // that makes the truncation permanent. Fresh object per build, so no explicit clear needed.
  bool everDroppedForHeap() const { return everDroppedForHeap_; }
  // True when any page was closed early by the emergency split (glyph vector could not grow on
  // a heap dip). No content is lost, but the pagination is degraded -- pages end at arbitrary
  // fill levels -- so the build path treats it like a drop: usable now, rebuilt next open.
  bool everSplitForHeap() const { return everSplitForHeap_; }
  // Pin stream_'s backing store once at build start, while the heap is freshest. Mid-build
  // growth (alloc-copy-free every few dozen entries) interleaved with ruby-string churn walks
  // the buffer through the heap and shreds the largest contiguous block -- observed on a real
  // device collapsing maxAlloc 59K -> 4K over one furigana-dense chapter until an unrelated
  // allocation aborted. With the batch cadence (BATCH_CHARS=160) and run slicing
  // (RUN_SLICE_CHARS=170, exact char counting) 512 entries are never exceeded, so after this
  // call stream_ never reallocates for the whole build. clear() in reset() keeps capacity.
  void preallocateStream();
  // Number of characters currently buffered for layout. Callers batching a long chapter use this
  // to flush layoutPages()+reset() periodically so stream_ stays O(batch) instead of O(chapter)
  // -- a whole chapter's worth of PendingChars (32 bytes each) cannot fit in RAM on-device.
  size_t pendingCount() const { return stream_.size(); }

  // Inline images: an image placed in the text flow, taking `columns` whole columns (on one page)
  // at the position it appears. The image is a glyph whose codepoint is IMAGE_MARKER_BASE + id and
  // whose text is "path\tsrc\twidth\theight"; VerticalTextBlock draws it across those columns.
  static constexpr uint32_t IMAGE_MARKER_BASE = 0xF0000;
  static bool isImageMarker(uint32_t cp) { return cp >= IMAGE_MARKER_BASE && cp < IMAGE_MARKER_BASE + 0x10000; }
  void addInlineImage(std::string info, uint16_t columns, int widthPx);

  // List markers: stream entries past the last Unicode codepoint, so no text rule applies to them. The
  // CssListStyleType is in bits 16 and up, the number below them.
  static constexpr uint32_t LIST_MARKER_BASE = 0x110000;
  // Control characters that XML does not allow in a book, so the extractor can put them in a run's
  // text. None of them counts in text offsets: horizontal books do not count a <br> either.
  static constexpr char LINE_BREAK = '\v';   // <br>
  static constexpr char BLANK_LINE = '\f';   // keeps the current column blank, except at the top of a page
  static constexpr char ROW_START = '\x0e';  // the first column of a table row starts above the others
  static constexpr char CELL_GAP = '\x0f';   // the space between two cells of a table row
  static constexpr char NO_LINE = '\x10';    // a <br> that ends no line: laid out like a tab
  static constexpr int CELL_GAP_ROWS = 2;
  static bool isLayoutMark(const uint32_t cp) {
    return cp == BLANK_LINE || cp == ROW_START || cp == CELL_GAP || cp == NO_LINE;
  }
  static bool isCountedCodepoint(const uint32_t cp) {
    return cp != static_cast<uint8_t>(LINE_BREAK) && !isLayoutMark(cp);
  }
  static bool isCounted(const char c) {
    return (static_cast<uint8_t>(c) & 0xC0) != 0x80 && isCountedCodepoint(static_cast<uint8_t>(c));
  }
  static uint32_t countedChars(const std::string& s) {
    return static_cast<uint32_t>(std::count_if(s.begin(), s.end(), isCounted));
  }
  static uint32_t countedChars(const RubyRun& run) { return run.textCounted ? countedChars(run.baseText) : 0; }
  static bool isListMarker(const uint32_t cp) { return cp >= LIST_MARKER_BASE; }
  static uint32_t codepointOf(const ListMarker& marker) {
    return LIST_MARKER_BASE + (static_cast<uint32_t>(marker.type) << 16) + marker.number;
  }
  static ListMarker listMarkerOf(const uint32_t cp) {
    return {static_cast<CssListStyleType>((cp - LIST_MARKER_BASE) >> 16), static_cast<uint16_t>(cp - LIST_MARKER_BASE)};
  }
  // Horizontal distance between two column origins, for sizing an inline image in columns.
  int columnAdvancePx() const;
  void setColumnGapPx(int gapPx) { columnGapPx_ = gapPx; }
  // The reader's Character Spacing setting, in px: added to the one-em step between characters
  // down a column (字間). 0 is solid setting (ベタ組み).
  void setCharacterSpacingPx(int spacingPx) { characterSpacingPx_ = spacingPx; }
  // Extra right-side padding (in pixels) reserved for vertical ruby so it
  // doesn't clip against the right edge.
  void setRightPaddingPx(int padPx) { rightPaddingPx_ = (padPx < 0) ? 0 : padPx; }
  // Furigana is drawn: a reading longer than its base spaces the base out (JLREQ 3.3.8).
  void setRubyShown(const bool shown) { rubyShown_ = shown; }
  // Ruby size relative to the base, 8.8 fixed point (see RubySize.h).
  void setRubyScale(const uint16_t scale) { rubyScale_ = scale; }

 private:
  const GfxRenderer& renderer_;
  int fontId_;
  // The font a glyph or character of this slot is measured with: its publisher family, else fontId_.
  int fontOf(const uint8_t slot) const {
    const int id = bookfonts::fontIdForSlot(slot);
    return id != 0 ? id : fontId_;
  }
  uint16_t viewportWidth_;
  uint16_t viewportHeight_;
  int columnGapPx_ = 0;
  int characterSpacingPx_ = 0;
  int rightPaddingPx_ = 0;
  bool rubyShown_ = false;
  uint16_t rubyScale_ = 128;

  struct PendingChar {
    uint32_t codepoint : 24 = 0;  // a character, or an image or list marker
    uint32_t listRows : 8 = 0;    // see RubyRun::listRows
    uint32_t paragraphIndex : 18 = 0;
    uint32_t fontSlot : 5 = 0;     // see VerticalGlyph::fontSlot
    uint32_t linkId : 8 = 0;       // see VerticalGlyph::linkId
    uint32_t afterHidden : 1 = 0;  // see RubyRun::afterHidden
    uint32_t byteOffset{};
    uint8_t style{};
    uint8_t emphasis : 1 = 0;
    // The book's text-indent for a paragraph starting at this character, in quarter ems.
    uint8_t indentQuarters : 7 = 0;
    // This character's share of its ruby, as a span of rubyPool_ (0 = none). A span rather than a
    // std::string keeps the entry at 24 bytes instead of 44: stream_ reserves 512 of them for the
    // whole build.
    uint16_t rubyLen : 10 = 0;  // a character's share of a reading; setRuby() caps it
    uint16_t scale8 : 6 = 8;    // see VerticalGlyph::scale8
    // See RubyRun::visibleTextOffset. Carried per character so the page that a character
    // opens can be stamped with it; NOT carried on VerticalGlyph, which is deliberately a
    // fixed-size POD (4 bytes x ~500 glyphs/page is a page buffer this device cannot spare).
    uint32_t visibleTextOffset = 0;
    uint32_t rubyOffset = 0;
  };
  static_assert(sizeof(PendingChar) == 24, "stream_ reserves 512 of these for the whole build");
  // Ruby text of the characters in stream_; cleared with it. carriedRubyPool_ holds the ruby of
  // carriedRunTail_ across the reset between batches.
  std::string rubyPool_;
  std::string carriedRubyPool_;
  // A run after hidden text was added: the next character pushed is PendingChar::afterHidden.
  bool afterHidden_ = false;
  bool takeAfterHidden() {
    const bool after = afterHidden_;
    afterHidden_ = false;
    return after;
  }
  std::string rubyOf(const PendingChar& pc) const {
    return pc.rubyLen ? rubyPool_.substr(pc.rubyOffset, pc.rubyLen) : std::string();
  }
  // Appends a ruby slice for `pc` when the pool can grow without exhausting the heap; a slice that
  // does not fit is dropped and the build flagged as degraded.
  void setRuby(PendingChar& pc, const char* s, size_t len);
  // Moves a carried character back into stream_ with its ruby re-pooled.
  void pushCarried(PendingChar& c);

  // Flattened, paragraph-tagged codepoint stream built up by addParagraph()
  // and consumed by layoutPages(). Paragraph boundaries are recorded as a
  // forced column break (a new paragraph always starts at the top of a
  // fresh column, matching how horizontal layout starts a new line).
  std::vector<PendingChar> stream_;
  // Queued inline images, indexed by marker codepoint - IMAGE_MARKER_BASE: the glyph text and the
  // columns each spans. Kept across batches (a marker may be laid out in a later batch); cleared
  // with the chapter.
  struct InlineImage {
    std::string info;
    uint16_t columns{};
    int16_t widthPx{};
  };
  std::vector<InlineImage> inlineImages_;
  std::vector<size_t> paragraphBreaksBeforeIndex_;

  // Set once free heap drops critically low; remaining characters/paragraphs for this chapter
  // are silently dropped instead of risking an OOM abort inside stream_'s reallocation (see
  // canPushStreamChar()).
  bool oom_ = false;
  bool everDroppedForHeap_ = false;  // see everDroppedForHeap()
  bool everSplitForHeap_ = false;    // see everSplitForHeap()

  // Boxed-block state. inBox_/boxStartCol_ persist across batches (a box can span many flushes);
  // the marker vectors are per-batch (cleared in reset(), with boundary carry flags above).
  std::vector<size_t> boxStartsBeforeIndex_;
  std::vector<size_t> boxEndsBeforeIndex_;
  bool boxStartCarry_ = false;
  bool boxEndCarry_ = false;
  bool inBox_ = false;
  uint16_t boxStartCol_ = 0;
  std::vector<VerticalBlockParams> blockParamsQueue_;  // FIFO, one entry per markBlockStart
  bool blockOpen_ = false;                             // a markBlockStart with no markBlockEnd yet
  VerticalBlockParams activeBlock_;                    // valid while inBox_
  uint8_t listRows_ = 0;  // RubyRun::listRows of the paragraph being placed, capped to the column
  // Geometry snapshot from the last layoutPages() call so finalizePendingPage() (called outside
  // layoutPages) can still close an open box rect on the final page.
  int boxGeomCellPx_ = 0;
  int boxGeomRowPitchPx_ = 0;
  int boxGeomColumnAdvancePx_ = 0;
  int boxGeomUsableWidthPx_ = 0;
  // Rows a column INSIDE a box may use: short of a full column by boxFootReservePx_, so the
  // bottom rule has its inset below the last character without crossing the text area's foot.
  uint16_t boxGeomRowsInBox_ = 0;
  uint16_t boxGeomRowsFull_ = 0;  // rows of a column with no foot reserve
  int boxFootReservePx_ = 0;
  // 0.25em: the inset between the text and the rule, the same on all four sides (1px floor).
  // Open-coded rather than std::max so this header needs no <algorithm>.
  [[nodiscard]] int boxPadPx() const { return boxGeomCellPx_ / 4 > 1 ? boxGeomCellPx_ / 4 : 1; }
  bool boxContinuedFromPrevPage_ = false;
  void appendBoxRectToPage(VerticalPage& p, uint16_t startCol, uint16_t endCol, bool openLeft, bool openRight) const;
  // Width of each column on the page being filled (0 = nothing measured: one body em), and the
  // previous page's, for a character pulled back onto it. Text larger than the body widens its column.
  // Columns tracked per page: far more than a page holds (about 40 at the smallest font in
  // landscape); any past it are taken as body width.
  static constexpr uint16_t MAX_PAGE_COLUMNS = 64;
  mutable uint16_t pendingColW_[MAX_PAGE_COLUMNS] = {};
  uint16_t prevPageColW_[MAX_PAGE_COLUMNS] = {};
  // Whether any column on the page (the previous page) is wider than a body em. Most pages are all
  // body text, and then the widths need neither resolving nor clearing.
  bool pendingColWidened_ = false;
  // Scratch for spreading a finished page's columns to the foot in one pass (see the layout).
  int16_t spreadLastRow_[MAX_PAGE_COLUMNS] = {};
  uint16_t spreadLastY_[MAX_PAGE_COLUMNS] = {};
  uint8_t spreadLastScale_[MAX_PAGE_COLUMNS] = {};
  int16_t spreadPx_[MAX_PAGE_COLUMNS] = {};
  bool prevPageColWidened_ = false;
  int columnWidthPx(const uint16_t (&widths)[MAX_PAGE_COLUMNS], uint16_t col) const;
  int columnLeftPx(const uint16_t (&widths)[MAX_PAGE_COLUMNS], uint16_t col) const;
  // How far a glyph placed against the one-em grid moves once its column's real width is known.
  int columnXDelta(const uint16_t (&widths)[MAX_PAGE_COLUMNS], const VerticalGlyph& g) const;
  // Moves every glyph of a finished page to its column's real place.
  void resolveColumnX(VerticalPage& p) const;
  void spreadPageToFoot(VerticalPage& pg, uint16_t columns);
  // Ends pendingPage_: the chapter's last page, or one that something else follows (an image page).
  void closeLastPage();
  void clearColumnWidths();
  void alignBlockColumns(VerticalPage& p, uint16_t startCol, uint16_t endCol) const;
  static uint16_t lastBlockColumn(const VerticalPage& p, uint16_t startCol);

  // The page currently being filled by layoutPages(), plus its fill position -- persists ACROSS
  // layoutPages() calls (when isFinalFlush=false) so a batch boundary landing mid-page continues
  // the same page on the next call instead of finalizing it early and starting a fresh one. See
  // layoutPages()'s isFinalFlush doc comment for the full rationale.
  VerticalPage pendingPage_;
  // A page already handed to onPageReady, kept for its buffers: the next page reuses them instead
  // of allocating and growing a glyph vector between the build's other allocations.
  VerticalPage recycledPage_;
  // A paragraph break recorded at exactly the end of a batch's stream (trailing newline) --
  // carried across reset() and re-recorded at the start of the next batch. See layoutPages().
  // A rotated Latin run that reaches the end of a non-final batch is NOT placed: the layout
  // gathers a run only within one batch, so placing it would render "authority" as "au", a blank
  // cell, then "thority". Its characters are held here and prepended to the next batch, where the
  // rest of the word joins them. Survives reset(), which clears the stream itself.
  std::vector<PendingChar> carriedRunTail_;
  bool pendingTrailingBreak_ = false;
  uint16_t pendingColumn_ = 0;
  uint16_t pendingRow_ = 0;
  uint16_t pendingStartRow_ = 0;  // the row the pending column's text starts at
  int pendingRowY_ = 0;           // pixel top of the next cell in the pending column, carried like the row
  // Cell top of the last glyph placed, of a sideways run its last cell's: for rules that add to its column.
  int pendingLastCellTop_ = 0;
  // The current column's slide (see layoutPages()): carried like the row, or a batch boundary
  // inside a slid column drops it and the next glyph lands on the one before (#415).
  int pendingColumnYShift_ = 0;
  uint16_t pendingShiftColumn_ = UINT16_MAX;
  // Columns of the pending page that oidashi pushed characters out of, by column index. They end
  // short mid-paragraph and are justified to the foot however much is missing.
  uint64_t oidashiColumns_ = 0;
  bool pendingPageValid_ = false;  // false until the first layoutPages() call initializes pendingPage_
  // True once any page (streamed via callback or returned) has been produced across the whole
  // chapter, i.e. across every layoutPages() call since construction. Used only at the final flush
  // to decide whether an otherwise-empty trailing page still needs to be emitted so a genuinely
  // empty chapter gets one (possibly blank) page rather than zero -- checking the local `pages`
  // vector alone isn't enough once pages can be streamed out mid-call and earlier batches may
  // already have produced real pages.
  bool anyPageEverProduced_ = false;
  // Source position of the character being placed. finalizePageIfNeeded() seeds a page opened
  // mid-character from it, which the empty-page stamp cannot reach. See
  // VerticalPage::visibleTextOffset.
  uint32_t lastCharOffset_ = 0;

  // Call before every stream_.push_back(). Only checks free heap when the vector is actually
  // about to reallocate (size == capacity) -- cheap in the common case where capacity headroom
  // from reserve() already covers this push. Returns false (and latches oom_) if a reallocation
  // would be needed and heap is too tight to risk it; the caller should skip this element.
  bool canPushStreamChar();

  // Mutable page-building state for one layoutPages() pass, with the placement rules that act on it.
  // Defined in the .cpp: it exists to give those rules a named home and an explicit set of state.
  // Nested so it can reach this class's private stream/box state directly.
  struct LayoutCursor;

  void reserveStreamFor(size_t utf8Bytes);
  // Per-run decode scratch for addAnnotatedParagraph(), reused across the runs of one batch and
  // released by reset() (see there).
  std::vector<size_t> scratchOffsets_;
  std::vector<uint32_t> scratchCps_;
  std::vector<uint32_t> scratchCpIndex_;
  std::vector<size_t> scratchBreaks_;
  std::vector<uint32_t> scratchRuby_;

  // Font metrics for this object's fontId, measured once and reused for every paragraph of the chapter.
  // Each probe pages its reference glyph (漢/中) in from the SD font, whose on-demand slot table is
  // small, so re-measuring per paragraph evicts real text glyphs -- it accounted for ~27% of all SD
  // glyph loads during a chapter build.
  //
  // Cache only a SUCCESSFUL measurement: a probe against a font that is not resident yet returns a
  // fallback, and storing that freezes the fallback in for the whole chapter.
  int cellPxMemo_ = 0;
  int inkGapPxMemo_ = -1;
  int baselineInCellMemo_ = -1;

  void recordParagraphBreakAt(size_t idx);
};
