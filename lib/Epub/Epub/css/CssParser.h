#pragma once

#ifdef BOARD_HAS_PSRAM
#include <HalMemory.h>
#endif

#include <HalStorage.h>

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CssClassFilter.h"
#include "CssSelector.h"
#include "CssStyle.h"

/**
 * Lightweight CSS parser for EPUB stylesheets
 *
 * Parses CSS files and extracts styling information relevant for e-ink display.
 * Uses a two-phase approach: first tokenizes the CSS content, then builds
 * a rule database that can be queried during HTML parsing.
 *
 * Supported selectors:
 *   - Element selectors: p, div, h1, etc.
 *   - Class selectors: .classname
 *   - Combined: element.classname
 *   - Grouped: selector1, selector2 { }
 *   - Descendant: .callout p, div.sidebar span  (two compounds)
 *   - Child: blockquote > p                     (two compounds)
 *
 * Not supported (silently ignored):
 *   - Three or more compounds (.a .b p) -- rejected rather than approximated, see CssSelector.h
 *   - Pseudo-classes and pseudo-elements
 *   - Sibling combinators, attribute and id selectors, the universal selector
 *   - Media queries (content is skipped)
 *   - @import, @font-face, etc.
 */
class CssParser {
 public:
  // Bump when CSS cache format or rules change; section caches are invalidated when this changes
  // v10: border byte became a per-edge mask (v9 briefly stored a bool -- same size, new meaning)
  // v11: +textEmphasis/fontVariant/listStyleType bytes and defined bits 19-21
  // v12: border-top/bottom/left/right and the font shorthand are parsed; rules
  //      cached under v11 lack their edges/style bits.
  // v13: +font-size as a 12th CssLength and defined bit 22 -- the record grew by 5 bytes,
  //      so a v12 record cannot be read with the v13 layout.
  // v14: +inkMode (color/background-color polarity) as a 7th trailing enum byte and defined
  //      bit 23 -- the record grew by 1 byte, so a v13 record mis-parses under v14 framing.
  // v15: +page-break-{before,after,inside} packed into an 8th trailing enum byte and defined
  //      bit 24 -- one more byte again, so a v14 record is short by one under v15 framing.
  // v16: descendant (`A B`) and child (`A>B`) selectors are stored, under a key that is the
  //      normalized selector itself. The RECORD framing is unchanged; the bump exists because a
  //      v15 cache was written by a parser that dropped every such rule, so reusing it would
  //      silently keep the book unstyled with no way to notice.
  // v17: +line-height as a 13th CssLength and defined bit 25 -- the record grew by 5 bytes
  //      (77 -> 82 fixed), so a v16 record cannot be read with the v17 framing.
  // v18: +letter-spacing as a 14th CssLength (defined bit 28) and +text-transform/hyphens packed
  //      into a 9th trailing enum byte (defined bits 26/27) -- the record grew by 6 bytes
  //      (82 -> 88 fixed), so a v17 record cannot be read with the v18 framing.
  // v19: the existing border byte now also packs line style + 1..4px width, and display retains
  //      inline-block so close-time heading rules can shrink to their text. Framing is unchanged.
  // v21: CssPropertyFlags::anySet() omitted `border`, so a rule defining ONLY a border was
  //      discarded before it was stored. Framing is unchanged, but every cache up to v20 is
  //      missing all of them (145 rules on the EBPAJ template) while still validating cleanly.
  // v22: `X::first-letter` selectors are stored, under a key carrying the literal suffix.
  //      Framing is unchanged; the bump exists for the same reason v16's did -- a v21 cache
  //      was written by a parser that dropped every such rule, so reusing it would silently
  //      leave drop caps off with no way to notice.
  // v23: the CSS 2.1 one-colon spelling `X:first-letter` is accepted too. Framing is unchanged;
  //      same reason as v22 -- a v22 cache was written by a parser that dropped those rules.
  // v24: each record leads with the index of the stylesheet it came from, and the header lists the
  //      stylesheets (path + the index whose rules an identical copy shares), so a chapter applies
  //      only the stylesheets it links.
  // v25: white-space (pre / pre-wrap / break-spaces) is stored: defined bit 29, value in textFlags.
  //      Records are written in source order (selector-pool position), which the cascade uses
  //      to break specificity ties; a v24 cache holds them in selector order.
  // v26: each border side keeps its own style and width: four spec bytes after textFlags. The
  //      stylesheet table is followed by one u64 per stylesheet: the stylesheets it @imports, so a
  //      chapter linking only an EBPAJ book-style.css also applies the sheets it imports.
  // v27: upstream merge (their v19): `font-weight: inherit` and `font-style: inherit` are stored
  //      as a third value instead of falling back to normal. Framing is unchanged.
  // v28: a margin's `auto` is stored as CssUnit::Auto instead of 0px (vertical block alignment).
  //      Framing is unchanged.
  // v30: list-style-type keeps the CJK counter styles (CssListStyleType::CjkDecimal on). Framing is unchanged.
  // v31: list-style-type keeps the letter and roman styles (CssListStyleType::LowerAlpha on), and white-space:
  //      pre-line sets bit 4 of textFlags. Framing is unchanged.
  // v32: list-style-type keeps lower-greek (CssListStyleType::LowerGreek). Framing is unchanged.
  static constexpr uint8_t CSS_CACHE_VERSION = 32;

  // The stylesheets one chapter links, as indices into the book's stylesheet list. A record from a
  // stylesheet the chapter does not link is skipped on load: an image-page stylesheet's
  // `body { text-align: center }` must not centre every text chapter. Records with no recorded
  // source, and stylesheets past the tracked range, always apply. Default: everything applies.
  struct StylesheetFilter {
    static constexpr size_t MAX_TRACKED = 64;
    uint64_t linked = 0;
    bool all = true;
    void link(const size_t index) {
      all = false;
      if (index < MAX_TRACKED) linked |= uint64_t{1} << index;
    }
    [[nodiscard]] bool allows(const uint8_t source) const {
      return all || source >= MAX_TRACKED || ((linked >> source) & 1u) != 0;
    }
  };
  static constexpr uint8_t SOURCE_UNKNOWN = 0xFF;

  // One @font-face rule: the family it names, the style it serves, and the font file as a path
  // inside the EPUB (resolved against its stylesheet).
  struct FontFaceRule {
    uint16_t familyKey = 0;  // fontFamilyKeyOf()
    bool bold = false;
    bool italic = false;
    std::string href;
  };
  static constexpr size_t MAX_FONT_FACES = 16;

  explicit CssParser(std::string cachePath) : cachePath(std::move(cachePath)) {}
  ~CssParser() = default;

  // Non-copyable
  CssParser(const CssParser&) = delete;
  CssParser& operator=(const CssParser&) = delete;

  /**
   * Load and parse CSS from a file stream.
   * Can be called multiple times to accumulate rules from multiple stylesheets.
   * @param source Open file handle to read from
   * @return true if parsing completed (even if no rules found)
   */
  bool loadFromStream(HalFile& source);

  /**
   * Look up the style for an HTML element from its tag, its classes and -- when the caller
   * tracks one -- the chain of elements it sits inside.
   *
   * Cascade: every matching rule is collected and applied in ascending CSS specificity, so
   * `p` < `div p` < `.note` < {`p.note`, `.callout p`} < `div p.note` < `.callout .note`.
   * Equal specificity (the braced pair above) resolves to the LAST match in enumeration order
   * -- simple before compound, outer ancestor before inner, descendant before child -- rather
   * than to document order, which the rule table does not preserve. See resolveStyle() in the
   * .cpp for why.
   *
   * @param tagName The HTML element name (e.g., "p", "div")
   * @param classAttr The class attribute value (may contain multiple space-separated classes)
   * @param path Open-element chain with THIS element on top; nullptr disables descendant and
   *             child matching (simple selectors are unaffected)
   * @return Combined style with all applicable rules merged
   */
  [[nodiscard]] CssStyle resolveStyle(std::string_view tagName, std::string_view classAttr,
                                      const CssElementPath* path = nullptr) const;

  /**
   * The `font-size` an element's `::first-letter` rule declares, if any. Returns false when the
   * table holds no first-letter rule for this element -- including the common case of a book
   * with none at all, which costs one bool test and no lookups.
   *
   * Only font-size is reported: it is the whole of what a drop cap needs from the pseudo-element
   * (the float and line-height a stylesheet pairs it with describe the wrap this renderer
   * performs itself), and returning a length rather than a CssStyle keeps first-letter rules out
   * of the block cascade entirely -- they are a separate key space, never merged over the
   * element's own style. Cascade among competing first-letter rules follows resolveStyle().
   */
  [[nodiscard]] bool resolveFirstLetterFontSize(std::string_view tagName, std::string_view classAttr,
                                                const CssElementPath* path, CssLength& out) const;

  /**
   * Parse an inline style attribute string.
   * @param styleValue The value of a style="" attribute
   * @return Parsed style properties
   */
  [[nodiscard]] static CssStyle parseInlineStyle(std::string_view styleValue);

  /**
   * Check if any rules have been loaded
   */
  [[nodiscard]] bool empty() const { return entryCount_ == 0; }

  /**
   * Get count of loaded rule sets
   */
  [[nodiscard]] size_t ruleCount() const { return entryCount_; }

  /**
   * Clear all loaded rules
   */
  // Empties the table for reuse between stylesheets. The pool ALLOCATIONS are kept: they are
  // reused by the next file instead of being freed and regrown, which is the whole point of
  // parsing one file at a time. ruleGrowthStopped_ clears with them -- the next file gets a
  // fair attempt at the capacity that just came free.
  void clear() {
    entryCount_ = 0;
    selectorPoolSize_ = 0;
    styleCount_ = 0;
    ruleGrowthStopped_ = false;
  }

  // clear() plus the pool allocations themselves. The parser lives on the Epub for the whole
  // reading session, so pools kept after the last stylesheet sit mid-heap for good (36 KB for a
  // heavy book, splitting the region a chapter build needs). A later build reloads the table
  // from the on-disk cache and grows fresh pools.
  void releasePools() {
    clear();
    entries_.reset();
    selectorPool_.reset();
    for (auto& chunk : styleChunks_) chunk.reset();
    styleHashes_.reset();
    entryCapacity_ = 0;
    selectorPoolCapacity_ = 0;
    styleCapacity_ = 0;
  }

  /**
   * True if a parse had to drop selectors because the heap ran low (transient condition, NOT
   * the deterministic MAX_RULES cap). A partial rule table must not be persisted: the cached
   * rule count becomes the permanent styling for every future open, even after the heap
   * recovers. Callers check this before saveToCache().
   */
  [[nodiscard]] bool wasHeapTruncated() const { return heapTruncated_; }

  /**
   * True if the last loadFromCache(), collectVerticalStyles(), loadStyleBlocks() or
   * appendChapterVerticalStyles() failed although there may be rules: a card read failed or the
   * heap was too low. The chapter must not be saved without its styles; the next try can succeed.
   * Do not delete the cache file: a full CSS re-parse needs more heap than the load and drops every
   * saved chapter. A damaged one is found by validateCache() at the next book open.
   */
  [[nodiscard]] bool loadCanRetry() const { return loadCanRetry_; }

  /**
   * Check if CSS rules cache file exists
   */
  bool hasCache() const;
  // Same check before a CssParser exists (Epub::load creates it).
  static bool hasCacheAt(const std::string& bookCachePath);

  /**
   * Delete CSS rules cache file exists
   */
  void deleteCache() const;

  /**
   * Save parsed CSS rules to a cache file.
   * @return true if cache was written successfully
   */
  bool saveToCache() const;

  /**
   * Load CSS rules from a cache file.
   * Clears any existing rules before loading.
   * usedClasses (optional): class names actually present in the chapter being built. When set,
   * class-based selectors whose class is not among them are skipped -- the full EBPAJ template
   * defines hundreds of utility-class variants per writing mode, and materializing all of them
   * (observed: the 1500-rule cap) cannot fit in a mid-session heap, while a single chapter uses
   * a few dozen. Tag-type selectors are always loaded.
   * stopWhen (optional): asked before each rule that is kept; true ends the load as on a low heap.
   * @return true if cache was loaded successfully
   */
  bool loadFromCache(const CssClassFilter* usedClasses = nullptr, const StylesheetFilter* stylesheets = nullptr,
                     bool (*stopWhen)() = nullptr);

  /**
   * Structurally validate the cache file WITHOUT materializing the rule map. Book open only
   * needs to know "is the cache present and readable" -- building the full map (thousands of
   * small allocations for a heavy book) just to throw it away was itself the low-heap failure
   * that triggered the delete/re-parse cascade. Walks version, rule count, and every record's
   * framing using a few stack bytes. Removes the file on version mismatch (like loadFromCache).
   */
  bool validateCache() const;

  /**
   * Incremental cache writing, one flush per parsed CSS file, so only ONE file's rules are ever
   * resident while parsing (a heavy book's full table blocked the remaining files from parsing
   * at all: 818 resident rules left ~23KB free vs the 64KB the next parse needs).
   * Usage: beginCacheAppend() once, then per file: parse -> appendRulesToCache() -> clear().
   * Finish with endCacheAppend(discard): discard=true (or zero rules) deletes the file instead.
   * Duplicate selectors across files are resolved at load time (loadFromCache merges like the
   * parser does).
   */
  // sources: the book's stylesheet paths, in the order setSource() indexes them. aliases[i] is the
  // stylesheet whose rules stylesheet i shares: itself, or the original it is an identical copy of
  // (copies are parsed once). Both may be null for a cache that records no sources.
  bool beginCacheAppend(const std::vector<std::string>* sources = nullptr, const uint8_t* aliases = nullptr);
  // Tags the rules appended next with the stylesheet they came from.
  void setSource(const size_t index) {
    currentSource_ = index < StylesheetFilter::MAX_TRACKED ? static_cast<uint8_t>(index) : SOURCE_UNKNOWN;
  }
  bool appendRulesToCache();

  // The filter for a chapter that links `linkedPaths` (resolved archive paths). A chapter that
  // links no stylesheet, or none the cache knows, gets every rule -- as before this existed.
  [[nodiscard]] StylesheetFilter stylesheetFilterFor(const std::vector<std::string>& linkedPaths) const;
  bool endCacheAppend(bool discard);

  // The @font-face rules of the book whose cache is at bookCachePath (empty when it has none).
  static std::vector<FontFaceRule> loadFontFaces(const std::string& bookCachePath);

  // VerticalBlockStyle::blockAlign values.
  static constexpr uint8_t VERTICAL_BLOCK_CENTER = 1;
  static constexpr uint8_t VERTICAL_BLOCK_END = 2;
  /**
   * Distilled per-block layout parameters the VERTICAL engine consumes, in em units (the
   * layout converts em -> cells). Populated from unscoped rules plus the EBPAJ "v|" scope.
   */
  struct VerticalBlockStyle {
    float startEm = 0;   // v margin-top: every column of the block starts this many cells down
    float beforeEm = 0;  // v margin-right: extra gap before the block's first column
    float afterEm = 0;   // v margin-left: extra gap after the block's last column
    // text-indent, when indentSet: a paragraph's first column starts this far down. Negative for a hanging indent
    // (negative text-indent with a padding-top): the other columns start this far down instead.
    float indentEm = 0;
    // From a rule for vertical text alone (EBPAJ .vrtl): it wins over the others of its specificity.
    bool verticalScope : 1 = false;
    bool startSet : 1 = false;  // a margin the rule sets, also to 0
    bool beforeSet : 1 = false;
    bool afterSet : 1 = false;
    bool indentSet : 1 = false;
    bool alignSet : 1 = false;     // text-align, at the head of the column unless one of these is set:
    bool alignCenter : 1 = false;  // text-align: center -> column content vertically centered
    bool alignEnd : 1 = false;     // text-align: right/end -> each column ends at the foot
    bool borderSet : 1 = false;    // border: borderEdges, which is 0 for `none`
    bool displaySet : 1 = false;   // display: `none` when hidden is set too
    bool hidden : 1 = false;
    // font-size relative to the parent's size (em, %) rather than the body's (px, rem, keywords).
    bool fontScaleOfParent : 1 = false;
    // font-family as a bookfonts slot (0 = not set). Resolved when the rules are collected, which
    // happens while the book's fonts are loaded.
    uint8_t fontSlot : 5 = 0;
    uint8_t blockAlign : 2 = 0;  // VERTICAL_BLOCK_*: auto head/foot margins place the whole block; set with startEm
    uint8_t whiteSpacePlus1 : 2 = 0;  // white-space as CssWhiteSpace + 1; 0 = not set
    uint8_t borderEdges : 4 = 0;      // CssStyle::BORDER_* edge mask; vertical rendering stays solid
    uint8_t listTypePlus1 : 5 = 0;    // list-style-type as CssListStyleType + 1; 0 = not set
    uint8_t weightPlus1 : 2 = 0;      // font-weight as CssFontWeight + 1, Normal or Bold; 0 = not set
    // font-size as a multiple of that size, in 32nds; 0 = not set. A byte keeps the rule at 32 bytes.
    uint8_t fontScale32 = 0;
    [[nodiscard]] float fontScale() const { return fontScale32 / 32.0f; }
    [[nodiscard]] std::optional<CssWhiteSpace> whiteSpace() const {
      return whiteSpacePlus1 != 0 ? std::optional(static_cast<CssWhiteSpace>(whiteSpacePlus1 - 1)) : std::nullopt;
    }
    // Whether the rule makes text bold (font-weight: bold, bolder, 700 and up) or normal; nothing when unset.
    [[nodiscard]] std::optional<bool> bold() const {
      return weightPlus1 != 0 ? std::optional(weightPlus1 - 1 == static_cast<int>(CssFontWeight::Bold)) : std::nullopt;
    }
    [[nodiscard]] std::optional<CssListStyleType> listType() const {
      return listTypePlus1 != 0 ? std::optional(static_cast<CssListStyleType>(listTypePlus1 - 1)) : std::nullopt;
    }
    [[nodiscard]] bool any() const {
      return startSet || beforeSet || afterSet || indentSet || alignSet || borderSet || displaySet ||
             fontScale32 != 0 || fontSlot != 0 || listTypePlus1 != 0 || whiteSpacePlus1 != 0 || weightPlus1 != 0;
    }
    // Whether the style only sets font-weight or puts back a default (text-align: left, border: none,
    // margin: 0, display: block).
    [[nodiscard]] bool minor() const {
      VerticalBlockStyle rest = *this;
      rest.weightPlus1 = 0;
      rest.startSet = startEm > 0 || blockAlign != 0;
      rest.beforeSet = beforeEm > 0;
      rest.afterSet = afterEm > 0;
      rest.alignSet = alignCenter || alignEnd;
      rest.borderSet = borderEdges != 0;
      rest.displaySet = hidden;
      return any() && !rest.any();
    }
    // Sets what `over` sets, on top of this style.
    void apply(const VerticalBlockStyle& over) {
      if (over.startSet) {
        startSet = true;
        startEm = over.startEm;
        blockAlign = over.blockAlign;
      }
      if (over.beforeSet) {
        beforeSet = true;
        beforeEm = over.beforeEm;
      }
      if (over.afterSet) {
        afterSet = true;
        afterEm = over.afterEm;
      }
      if (over.indentSet) {
        indentSet = true;
        indentEm = over.indentEm;
      }
      if (over.alignSet) {
        alignSet = true;
        alignCenter = over.alignCenter;
        alignEnd = over.alignEnd;
      }
      if (over.borderSet) {
        borderSet = true;
        borderEdges = over.borderEdges;
      }
      if (over.displaySet) {
        displaySet = true;
        hidden = over.hidden;
      }
      if (over.fontSlot != 0) fontSlot = over.fontSlot;
      if (over.listTypePlus1 != 0) listTypePlus1 = over.listTypePlus1;
      if (over.whiteSpacePlus1 != 0) whiteSpacePlus1 = over.whiteSpacePlus1;
      if (over.weightPlus1 != 0) weightPlus1 = over.weightPlus1;
      if (over.fontScale32 != 0) {
        fontScale32 = over.fontScale32;
        fontScaleOfParent = over.fontScaleOfParent;
      }
    }
    // This style with everything but font-family unset.
    [[nodiscard]] VerticalBlockStyle fontSlotOnly() const {
      VerticalBlockStyle only;
      only.fontSlot = fontSlot;
      only.verticalScope = verticalScope;
      return only;
    }
  };

  // One styled-block rule, keyed by hashes rather than the selector text: the vertical engine only
  // matches "tag", ".class" and "tag.class", so a tag hash (0 = any tag) and a class hash (0 = no
  // class) say everything a selector string did, in 32 bytes and without a heap string per rule.
  struct VerticalBlockRule {
    uint32_t tagHash = 0;
    uint32_t classHash = 0;
    VerticalBlockStyle style;
  };
  static_assert(sizeof(VerticalBlockRule) == 32, "the vertical build holds 256 of these");
  static_assert(static_cast<int>(CssFontWeight::Bold) + 1 < (1 << 2), "weightPlus1 is too narrow");
  static_assert(static_cast<int>(CssListStyleType::LowerGreek) + 1 < (1 << 5), "listTypePlus1 is too narrow");

  // What the vertical engine takes from a style: its block indents, hanging indent, text-indent,
  // centring and borders, in em, its list marker type and whether it is bold. The rules in the cache and a style=""
  // attribute map the same way.
  [[nodiscard]] static VerticalBlockStyle verticalBlockStyleOf(const CssStyle& css);

  // A chapter's own <style> blocks: the stylesheets inside its HTML, which the book's CSS cache does
  // not hold. Capped, so one chapter cannot take the heap.
  static constexpr size_t MAX_CHAPTER_STYLE_BYTES = 16 * 1024;
  // Adds the rules of htmlPath's <style> blocks to the loaded table (a horizontal chapter build),
  // after the book's stylesheets so they win ties as they would in a browser. False when there are none or they
  // could not be read (see loadCanRetry()).
  bool loadStyleBlocks(const std::string& htmlPath);
  // The same rules for the vertical engine, merged into `out` within its reserved capacity. Uses and
  // then frees this parser's table: the vertical build keeps none. Returns how many were added; 0 also when they could
  // not be read (see loadCanRetry()).
  size_t appendChapterVerticalStyles(const std::string& htmlPath, std::vector<VerticalBlockRule>& out);
  // The chapter file scanned last is being replaced: the next build scans it again.
  void forgetChapterStyleScan() { chapterWithoutStyles_.clear(); }
  // Case-insensitive FNV-1a over a selector piece (tag name or class token). Never 0.
  static uint32_t blockSelectorHash(const char* s, size_t len);

  /**
   * Stream the on-disk rules cache and collect a VerticalBlockRule for every selector with at
   * least one vertical-relevant property, without materializing the rule map. Returns the number
   * collected (bounded by maxOut), or 0 when the cache could not be read (see loadCanRetry()).
   */
  size_t collectVerticalStyles(std::vector<VerticalBlockRule>& out, size_t maxOut = 256,
                               const StylesheetFilter* stylesheets = nullptr) const;

 private:
  // Lookup key for a multi-piece selector: the pieces are hashed and compared as if
  // concatenated, so a composite key is looked up without materializing the concatenation in
  // a scratch buffer. The pieces are a caller-owned run (CssSelector::forEachCandidate fills
  // a stack array), which must outlive the find() call -- as a local array in the calling
  // scope always does.
  // Storage: selectors and styles in flat, bounded pools rather than a node-per-rule map.
  // Every growth step is fallible (makeUniqueNoThrow) and capped, so a heavy stylesheet stops
  // growing instead of fragmenting DRAM or aborting. entries_ is kept sorted by the stored
  // selector so a lookup is a binary search; compound selectors live in the SAME array under
  // their normalized key (".callout p", "blockquote>p") and cost no more than a simple one.
  // Selectors are stored ASCII-lowercased, which is what makes matching case-insensitive.
  struct SelectorEntry {
    uint32_t offset;      // into selectorPool_
    uint16_t styleIndex;  // into the style chunks (styleRef)
    uint16_t length;
  };
  static_assert(sizeof(SelectorEntry) == 8);

  enum class PoolResult : uint8_t { Ready, Limit, OutOfMemory };
  enum class RuleInsertResult : uint8_t { Inserted, Merged, Limit, OutOfMemory };

  std::unique_ptr<SelectorEntry[]> entries_;
  std::unique_ptr<char[]> selectorPool_;
  // Style bodies in fixed chunks rather than one array: growing never copies the pool or needs
  // one large block.
  static constexpr size_t STYLE_CHUNK = 32;
  static constexpr size_t STYLE_CHUNK_COUNT = 8;  // STYLE_CHUNK * STYLE_CHUNK_COUNT = MAX_UNIQUE_STYLES
  std::unique_ptr<CssStyle[]> styleChunks_[STYLE_CHUNK_COUNT];
  CssStyle& styleRef(const size_t i) { return styleChunks_[i / STYLE_CHUNK][i % STYLE_CHUNK]; }
  const CssStyle& styleRef(const size_t i) const { return styleChunks_[i / STYLE_CHUNK][i % STYLE_CHUNK]; }
  // Style bodies are deduplicated: a template that repeats one declaration block across
  // hundreds of utility classes stores it once and points every entry at it.
  std::unique_ptr<uint32_t[]> styleHashes_;  // cheap reject before the byte compare
  uint16_t entryCount_ = 0;
  uint16_t entryCapacity_ = 0;
  uint32_t selectorPoolSize_ = 0;
  uint32_t selectorPoolCapacity_ = 0;
  uint16_t styleCount_ = 0;
  uint16_t styleCapacity_ = 0;
  // Latched once a pool refuses to grow. Further rules stop being added, but the ones already
  // stored keep resolving, so the page degrades rather than losing its cascade outright.
  bool ruleGrowthStopped_ = false;

  // Compare a stored entry against a run of pieces, as if the pieces were concatenated --
  // a composite key is looked up without materializing the concatenation in a scratch buffer.
  [[nodiscard]] int compareEntryToPieces(const SelectorEntry& entry, const std::string_view* pieces,
                                         size_t count) const;
  [[nodiscard]] size_t lowerBound(const std::string_view* pieces, size_t count, bool& exact) const;
  // Lookup over a run of pieces (a simple selector is a run of one).
  [[nodiscard]] const CssStyle* findStyle(const std::string_view* pieces, size_t count) const;
  [[nodiscard]] std::unique_ptr<uint16_t[]> sourceOrder() const;
  // One rule into the vertical engine's table: v|-scoped or unscoped, tag/class selectors only. The
  // table holds at most `maxOut` rules and its capacity; when it is full, a minor() rule gives way
  // to any other. False when the rule holds nothing the vertical engine reads.
  static bool addVerticalRule(std::vector<VerticalBlockRule>& out, std::string_view selector, const CssStyle& css,
                              size_t maxOut = SIZE_MAX);
  // Copies every <style> block's contents from the HTML into cssPath.
  enum class StyleScan : uint8_t { None, Found, Failed };  // Failed: a card error
  static StyleScan extractStyleBlocks(const std::string& htmlPath, const std::string& cssPath);
  // Reads the rules of those blocks into the table. Found only when all were read.
  StyleScan readStyleBlocks(const std::string& htmlPath);
  // The last chapter whose <style> blocks add no vertical rules, so a rebuild skips the scan.
  mutable std::string chapterWithoutStyles_;
  uint64_t chapterWithoutStylesFontStamp_ = 0;
  [[nodiscard]] std::string_view selectorAt(size_t index) const;
  [[nodiscard]] const CssStyle& styleAt(size_t index) const;
  PoolResult ensureEntryCapacity(size_t needed);
  PoolResult ensureSelectorPoolCapacity(size_t needed);
  PoolResult ensureStyleCapacity(size_t needed);
  PoolResult internStyle(const CssStyle& style, uint16_t& indexOut);
  RuleInsertResult insertOrMerge(std::string_view selector, const CssStyle& style);

  bool heapTruncated_ = false;         // see wasHeapTruncated()
  mutable bool loadCanRetry_ = false;  // see loadCanRetry()

  // Set when a rule with that combinator is present. resolveStyle walks the ancestor chain
  // only when one is set, so a book with no compound selectors (the common case) does the
  // exact same lookups it did before this existed. Sticky within a parser: clear() empties
  // the map as a write buffer between stylesheets, and a stale `true` costs lookups, never
  // correctness.
  bool hasDescendantRules_ = false;
  bool hasChildRules_ = false;
  // Same idea for the pseudo-element: resolveFirstLetterFontSize returns immediately unless
  // the table actually holds one, so a book without drop caps pays a single bool test per
  // block rather than a second pass of candidate lookups.
  bool hasFirstLetterRules_ = false;

  /** Record which combinators and pseudo-elements the table contains, from a stored key. */
  void noteCombinatorsIn(std::string_view key);

  // Incremental cache writing state (beginCacheAppend/appendRulesToCache/endCacheAppend).
  HalFile cacheAppendFile_;
  uint16_t appendedRuleCount_ = 0;
  bool cacheAppendActive_ = false;
  uint8_t currentSource_ = SOURCE_UNKNOWN;
  // Which stylesheets each one @imports, as stylesheet bit masks, collected while the cache is
  // built and patched into its imports block (at importsOffset_) when it is finished.
  const std::vector<std::string>* appendSources_ = nullptr;
  std::unique_ptr<uint64_t[]> appendImports_;
  uint8_t appendSourceCount_ = 0;
  size_t importsOffset_ = 0;
  void recordImport(std::string_view target);
  // @font-face rules seen while building the cache; written beside it by endCacheAppend.
  std::vector<FontFaceRule> fontFaces_;
  void recordFontFace(std::string_view body);
  bool saveFontFaces() const;

  static void writeRuleRecord(HalFile& file, uint8_t source, std::string_view selector, const CssStyle& style);
  // Reads the header's stylesheet table and returns `requested` widened to the stylesheets its
  // linked ones @import (transitively) and share rules with. The file must be positioned just
  // after the rule count. False on a read error or when the import masks could not be allocated.
  static bool readStylesheetTable(HalFile& file, const StylesheetFilter* requested, StylesheetFilter& effective);
  // Fixed-size style body in the cache record's byte order; `out` must hold RULE_FIXED_BYTES.
  static void encodeStyleWire(const CssStyle& style, uint8_t* out);
  // The style of a body encodeStyleWire() made. Values this build does not know become harmless ones.
  static void decodeStyleWire(const uint8_t* in, CssStyle& style);

  std::string cachePath;

  // What a collectVerticalStyles() result depends on besides the rules cache itself.
  struct VerticalStylesKey {
    uint64_t linked = 0;
    uint64_t fontStamp = 0;
    uint16_t maxOut = 0;
    bool all = true;
    bool operator==(const VerticalStylesKey&) const = default;
  };
  // css_vstyles.cache: complete collectVerticalStyles() results, so a chapter build after the
  // book is reopened does not scan the whole rules cache again.
  // v6: bit 5 of the list type byte became a 2-bit font-weight (bits 5 and 6), so normal is kept too. A
  //     full table keeps other rules before those that only set font-weight.
  // v7: the hanging indent is a negative indentEm, and flags tell a margin of 0, text-align: left, border: none
  //     and display from not set.
  static constexpr uint8_t VSTYLES_CACHE_VERSION = 7;
  static constexpr uint8_t VSTYLES_MAX_ENTRIES = 4;
  // Reads the entry for `key` into `out` (reserved for key.maxOut). False on a miss.
  bool loadVerticalStyles(const VerticalStylesKey& key, size_t rulesSize, std::vector<VerticalBlockRule>& out) const;
  void saveVerticalStyles(const VerticalStylesKey& key, size_t rulesSize,
                          const std::vector<VerticalBlockRule>& rules) const;

#ifdef BOARD_HAS_PSRAM
  // The last complete collectVerticalStyles() result, in PSRAM: a chapter rebuild (font size,
  // margins) then reads neither cache file.
  struct VerticalMemo {
    HalMemory::PsramBuffer rules;
    uint16_t count = 0;
    VerticalStylesKey key;
  };
  mutable VerticalMemo verticalMemo_;
  void rememberVerticalStyles(const VerticalStylesKey& key, const std::vector<VerticalBlockRule>& rules) const;
#endif
  // Called wherever the rules cache is written or removed: drops the memo and css_vstyles.cache.
  void invalidateVerticalMemo() const;

  /**
   * The colours seen so far inside ONE `{ ... }` rule block, as luma (0 = black, 255 = white).
   * Purely transient: it lives on the stack for the duration of the block and is folded into the
   * single CssStyle::inkMode byte by resolveInkMode(). Deliberately not a CssStyle member -- a
   * heavy book's rule map holds hundreds of styles at once and every byte there multiplies.
   */
  struct InkColors {
    static constexpr int16_t UNSET = -1;
    int16_t textLuma = UNSET;  // `color`
    int16_t bgLuma = UNSET;    // `background-color`
    [[nodiscard]] bool any() const { return textLuma != UNSET || bgLuma != UNSET; }
  };

  // Internal parsing helpers
  void processRuleBlockWithStyle(std::string_view selectorGroup, const CssStyle& style);
  static CssStyle parseDeclarations(std::string_view declBlock);
  static void parseDeclarationIntoStyle(std::string_view decl, CssStyle& style, InkColors& ink);
  /** Fold the block's colours into style.inkMode. Call once, after the block's last declaration. */
  static void resolveInkMode(CssStyle& style, const InkColors& ink);

  // Individual property value parsers
  static CssTextAlign interpretAlignment(std::string_view val);
  static CssFontStyle interpretFontStyle(std::string_view val);
  static CssFontWeight interpretFontWeight(std::string_view val);
  static CssTextDecoration interpretDecoration(std::string_view val);
  static CssTextEmphasis interpretTextEmphasis(std::string_view val);
  static CssListStyleType interpretListStyleType(std::string_view val);
  static CssLength interpretLength(std::string_view val);
  // interpretLength, but `auto` is kept as CssUnit::Auto (margins only).
  static CssLength interpretMargin(std::string_view val);
  /** Returns true only when a numeric length was parsed (e.g. 2em, 50%). False for auto/inherit/initial. */
  static bool tryInterpretLength(std::string_view val, CssLength& out);
};
