#pragma once

#include <HalStorage.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#ifdef BOARD_HAS_PSRAM
#include <HalMemory.h>
#endif

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ComplexShaper.h"
#include "EpdFont.h"
#include "EpdFontData.h"

class HalFile;

// On-disk binary format version for .cpfont files. Defined as a preprocessor
// macro (rather than a constexpr) so it can be stringified into the SD-fonts
// release URL — see FONT_MANIFEST_URL in FontDownloadActivity.h. No integer
// suffix because stringification would include it (e.g. `4U` → `"4U"`).
//
// The canonical version for the build tooling lives in
// lib/EpdFont/scripts/cpfont_version.py. This firmware-side copy must be
// bumped manually when the firmware is updated to support a new format.
// Reader enforcement: SdCardFont::load().
#define CPFONT_VERSION 4

class SdCardFont {
 public:
  static constexpr uint16_t MAX_PAGE_GLYPHS = 512;
  // prewarmStyle: the bitmap arena did not fit the largest free block.
  // Distinct from a missed-glyph count so the caller can retry smaller.
  static constexpr int PREWARM_ARENA_TOO_LARGE = -2;
  static constexpr uint8_t MAX_STYLES = 4;

  SdCardFont() : fontFileMutex_(xSemaphoreCreateMutex()) {}
  ~SdCardFont();
  // Owns raw buffers freed in dtor — no shallow-copy semantics. Make any
  // accidental pass-by-value or move a compile-time error.
  SdCardFont(const SdCardFont&) = delete;
  SdCardFont& operator=(const SdCardFont&) = delete;
  SdCardFont(SdCardFont&&) = delete;
  SdCardFont& operator=(SdCardFont&&) = delete;

  // Load .cpfont file: reads header + intervals into RAM, records file layout offsets.
  // Supports v4 (multi-style) format.
  // Returns true on success.
  bool load(const char* path);

  // True when this font FILE contains the codepoint, per the FULL interval table loaded at
  // load(). EpdFont::hasGlyph() on an SD font only answers residency in the current mini
  // font (on-demand glyphs resolve via glyphMissHandler), so it must not be used to judge
  // coverage -- confirmed on device: probing hasGlyph made every SD font look CJK-less.
  bool coversCodepoint(uint32_t cp, uint8_t styleId = 0) const;

  // Pre-read glyphs needed for the given UTF-8 text from SD card.
  // styleMask: bitmask of styles to prewarm (bit 0=regular, 1=bold, 2=italic, 3=bolditalic).
  // Default 0x0F = all present styles.
  // When metadataOnly=true, only glyph metrics are loaded (no bitmap data).
  // Incremental string prewarms accumulate up to MAX_PAGE_GLYPHS so adjacent
  // UI labels do not evict each other.
  // Complete render scans pass accumulate=false: rebuild for this page only,
  // while retaining buffers and allowing a resident subset hit.
  // Returns number of glyphs that couldn't be loaded (0 on full success).
  int prewarm(const char* utf8Text, uint8_t styleMask = 0x0F, bool metadataOnly = false, bool loadKernLig = true,
              bool accumulate = true);

  // Multi-string variant: extracts codepoints from `textCount` strings fetched
  // one at a time through `getter` (C-style callback: no std::function bloat,
  // and callers never build a concatenated copy — a heap-tight screen aborting
  // in a bare-new string append is exactly what this avoids). A null getter
  // result skips that index. Unique codepoints cap at MAX_PAGE_GLYPHS.
  // loadKernLig=false skips kern/ligature loading and the mini kern matrix:
  // UI fallback text (CJK titles) has no useful kern pairs, and the ~3KB class
  // tables plus per-rebuild matrix work were enough to OOM the batch on
  // heap-tight screens. Reader-quality paths keep the default.
  using TextGetter = const char* (*)(const void* ctx, uint32_t index);
  int prewarm(TextGetter getter, const void* ctx, uint32_t textCount, uint8_t styleMask = 0x0F,
              bool metadataOnly = false, bool loadKernLig = true, bool accumulate = true);

  // Build a compact advance-only table for layout measurement.
  // Extracts ALL unique codepoints from words (no MAX_PAGE_GLYPHS cap),
  // batch-reads advanceX from SD, stores in a sorted per-style table.
  // extraText: optional additional codepoints to warm in the same SD pass
  // (e.g. shaped Arabic presentation forms the measurement path will look up).
  // Returns number of codepoints not found in font coverage.
  int buildAdvanceTable(const char* utf8Text, uint8_t styleMask = 0x0F, const char* extraText = nullptr);
  // Packed variant: each segment holds consecutive NUL-terminated words
  // (paragraph word-arena chunks), scanned without per-word string objects.
  int buildAdvanceTablePacked(const char* const* segments, const size_t* segmentLens, size_t segmentCount,
                              bool includeSpace, bool includeHyphen, uint8_t styleMask = 0x0F,
                              const char* extraText = nullptr);

  // Look up advanceX for a codepoint from the advance table.
  // Returns the 12.4 fixed-point advance, or 0 if not found.
  uint16_t getAdvance(uint32_t codepoint, uint8_t style) const;

  // Returns true if advance table is populated for at least one style.
  bool hasAdvanceTable() const;

  // Free mini data for all styles and restore stub EpdFontData.
  // Preserves the persistent advance cache so repeated layout passes can reuse
  // previously fetched metrics.
  void clearCache();

  // clearCache() without the retention bet: the mini arenas go even with plenty of total free
  // heap, for a caller short on CONTIGUOUS heap. The advance tables and kern/ligature class maps
  // stay, so a layout in progress keeps measuring without reloading them.
  void releaseRenderCaches();

  // Drop the persistent advance cache. Call when unloading the SD font or
  // when font/size/family/glyph-table state changes, or to recover a failed bitmap allocation.
  void clearPersistentCache();

  // Returns pointer to the managed EpdFont for a given style.
  // Returns nullptr if the style is not present.
  EpdFont* getEpdFont(uint8_t style = 0);

  // Returns true if the given style is present in this font file.
  bool hasStyle(uint8_t style) const;

  // Resolve requested style bits to the closest present style.
  uint8_t resolveStyle(uint8_t style) const;

  // Resolve every requested style bit through fallback and return the actual
  // styles that need cache/advance preparation.
  uint8_t resolveStyleMask(uint8_t styleMask) const;

  // Number of styles present in this font file.
  uint8_t styleCount() const { return styleCount_; }

  // Returns true if the glyph pointer points into the overflow buffer.
  bool isOverflowGlyph(const EpdGlyph* glyph) const;

  // Returns the bitmap for an on-demand-loaded (overflow) glyph.
  const uint8_t* getOverflowBitmap(const EpdGlyph* glyph) const;

  // Extract SdCardFont* from an opaque glyphMissCtx pointer.
  // Used by GfxRenderer::getGlyphBitmap() to recover the SdCardFont from EpdFontData::glyphMissCtx.
  static SdCardFont* fromMissCtx(void* ctx);

  // True once after a loaded font first hits a corrupt glyph entry, so the UI can tell the user.
  static bool takeCorruptGlyphNotice() { return corruptGlyphNotice_.exchange(false); }

  struct Stats {
    uint32_t prewarmTotalMs = 0;
    uint32_t sdReadTimeMs = 0;
    uint32_t seekCount = 0;
    uint32_t uniqueGlyphs = 0;
    uint32_t bitmapBytes = 0;
  };
  void logStats(const char* label = "SDCF");
  void resetStats();
  const Stats& getStats() const { return stats_; }

  // Content hash of the file header + style TOC entries + shaping blobs (computed during load).
  // Used to generate deterministic font IDs for section cache invalidation.
  uint32_t contentHash() const { return contentHash_; }

 private:
#ifdef BOARD_HAS_PSRAM
  static constexpr size_t BITMAP_READ_BYTES = 16 * 1024;
  HalMemory::PsramBuffer bitmapReadBuffer_;
#endif
  // Per-style metadata (parsed from file header/TOC)
  struct CpFontHeader {
    uint32_t intervalCount = 0;
    uint32_t glyphCount = 0;
    uint8_t advanceY = 0;
    int16_t ascender = 0;
    int16_t descender = 0;
    bool is2Bit = false;
    uint16_t kernLeftEntryCount = 0;
    uint16_t kernRightEntryCount = 0;
    uint8_t kernLeftClassCount = 0;
    uint8_t kernRightClassCount = 0;
    uint8_t ligaturePairCount = 0;
  };

  // All per-style data: file offsets, intervals, kern/lig, prewarm cache, EpdFont
  struct PerStyle {
    CpFontHeader header{};

    // File layout offsets for this style's data sections
    uint32_t intervalsFileOffset = 0;
    uint32_t glyphsFileOffset = 0;
    uint32_t kernLeftFileOffset = 0;
    uint32_t kernRightFileOffset = 0;
    uint32_t kernMatrixFileOffset = 0;
    uint32_t ligatureFileOffset = 0;
    uint32_t bitmapFileOffset = 0;

    // Full intervals loaded from file (kept in RAM for codepoint lookup)
    EpdUnicodeInterval* fullIntervals = nullptr;
    EPD_PACKED_BEGIN
    struct BmpInterval16 {
      uint16_t first;
      uint16_t last;
      uint16_t offset;
    } EPD_PACKED_ATTR;
    EPD_PACKED_END
    static_assert(sizeof(BmpInterval16) == 6, "BmpInterval16 must remain compact");
    BmpInterval16* bmpIntervals = nullptr;
    bool intervalsAreBmp16 = false;
    // Packed form of a large BMP table (a sparse CJK subset: thousands of one- or two-glyph
    // runs, 23 KB at 6 bytes each). Per run, a varint gap from the end of the previous run and a
    // varint length minus one; no glyph offsets, since load() requires each run to start where
    // the previous one ended. A directory entry every PACK_BLOCK runs bounds a lookup to one
    // binary search plus one block decode, all in RAM.
    static constexpr uint32_t PACK_BLOCK = 32;
    struct PackBlock {
      uint16_t firstCp;     // first codepoint of the block's first run
      uint16_t glyphIndex;  // glyph index of that codepoint
      uint16_t byteOffset;  // where the block's first run starts in packedIntervals
    };
    uint8_t* packedIntervals = nullptr;
    PackBlock* packBlocks = nullptr;
    uint32_t packBlockCount = 0;
    uint32_t packedBytes = 0;
    bool intervalsArePacked = false;
    bool hasCoverageIndex() const { return fullIntervals || bmpIntervals || packedIntervals; }
    // Reads a packed table front to back, one run per call.
    struct PackCursor {
      uint32_t byte = 0;
      uint32_t nextCp = 0;
      uint32_t glyph = 0;
    };
    // The table may be shared with other styles and other loaded fonts; see releaseIntervals().
    // Codepoints above the BMP (rare kanji from JIS X 0213 plane 2) sort after every BMP
    // interval, so they form a tail of the on-disk table. Keeping that tail resident cost
    // ~3.5KB per style -- it also forces every interval to the 12-byte form -- on a heap
    // where the vertical build already dips to single-digit KB. The tail stays on the card
    // and is looked up per occurrence instead; these characters are far too rare for the
    // extra seek to matter. residentIntervalCount is what the in-RAM tables actually hold.
    uint32_t residentIntervalCount = 0;
    uint32_t tailIntervalFileOffset = 0;
    uint32_t tailIntervalCount = 0;

    // Persistent kern-class + ligature tables (lazy-loaded on first prewarm).
    // The full kern MATRIX is NOT resident — on Literata-class fonts a single
    // style's matrix is ~36-42KB contiguous, and 4 styles' worth won't fit
    // alongside bitmaps + framebuffer on a 380KB device. Only kernLeftClasses
    // and kernRightClasses (small codepoint→classId tables, ~3KB each) stay
    // resident; the matrix is reconstructed per-page as miniKernMatrix.
    EpdKernClassEntry* kernLeftClasses = nullptr;
    EpdKernClassEntry* kernRightClasses = nullptr;
    EpdLigaturePair* ligaturePairs = nullptr;
    bool kernLigLoaded = false;

    // Stub EpdFontData returned when not prewarmed
    EpdFontData stubData{};

    // Mini EpdFontData built during prewarm. Buffers are kept-if-fits across pages
    // (capacities below track allocated sizes): freeing and reallocating slightly
    // different sizes on every page turn was a primary heap fragmenter — each page's
    // freed hole rarely fit the next page's need, so maxAlloc eroded all session.
    // The per-render PrewarmScope calls clearCache() -> resetStyleMiniData(), which
    // keeps both the allocations AND the loaded data. Buffers: reuse means
    // ensureArrayCapacity early-returns once capacities converge on the book's
    // max, so page turns stop touching the allocator (the free/realloc-per-page
    // pattern was a primary heap fragmenter). Data: the next prewarm
    // subset-checks against the resident tables (see prewarmStyle), so the idle
    // prewarm of page N+1 serves the actual turn with zero SD reads. Retention
    // is bounded two ways in resetStyleMiniData(): a heap floor frees outright
    // under pressure, and sustained underuse (an outlier page's oversized bitmap
    // arena) frees after a few consecutive low-use rebuilds. freeStyleMiniData()
    // remains the full teardown (zeroes capacities) for style eviction / font
    // unload.
    EpdFontData miniData{};
    EpdUnicodeInterval* miniIntervals = nullptr;
    EpdGlyph* miniGlyphs = nullptr;
    uint8_t* miniBitmap = nullptr;
    uint32_t miniIntervalCount = 0;
    uint32_t miniGlyphCount = 0;
    uint32_t miniIntervalCapacity = 0;
    uint32_t miniGlyphCapacity = 0;
    uint32_t miniBitmapCapacity = 0;
    // Bitmap bytes the current page actually used (set by prewarmStyle), the
    // underuse-hysteresis signal; 0 = no bitmap built this scope (metadata-only
    // prewarm), which leaves the hysteresis counter untouched.
    uint32_t miniBitmapUsed = 0;
    // Exact bitmap bytes per glyph of the last requested set, for the arena retry.
    uint32_t measuredBytesPerGlyph = 0;
    uint8_t miniUnderuseRuns = 0;
    // True when the resident mini was built metadata-only (no bitmaps): it can
    // serve metadata requests but a full render request must rebuild.
    bool miniMetadataOnly = false;
    // Set by a rebuild, consumed by resetStyleMiniData: gates the underuse
    // hysteresis to one evaluation per rebuild (scopes reset twice, and subset
    // hits load nothing new to judge).
    bool miniHysteresisPending = false;

    // Per-page mini kern matrix (built by buildMiniKernMatrix on each full
    // prewarm). miniKernLeftClasses/miniKernRightClasses map ONLY the codepoints
    // used on the current page to renumbered class IDs (1..miniKern*ClassCount).
    // miniKernMatrix is a small miniKernLeftClassCount × miniKernRightClassCount
    // flat matrix. Typical Latin page: ~25×25 matrix = ~625 bytes per style vs
    // ~36KB for the full Literata matrix — ~50× reduction.
    EpdKernClassEntry* miniKernLeftClasses = nullptr;
    EpdKernClassEntry* miniKernRightClasses = nullptr;
    uint16_t miniKernLeftEntryCount = 0;
    uint16_t miniKernRightEntryCount = 0;
    uint8_t miniKernLeftClassCount = 0;
    uint8_t miniKernRightClassCount = 0;
    int8_t* miniKernMatrix = nullptr;
    // Kept-if-fits capacities, same rationale as the mini glyph buffers above.
    uint16_t miniKernLeftCapacity = 0;
    uint16_t miniKernRightCapacity = 0;
    uint32_t miniKernMatrixCapacity = 0;
    // True once the mini kern tables cover the resident mini glyph set (possibly
    // with no pairs). Subset hits skip the rebuild.
    bool miniKernBuilt = false;

    // Optional shaping section (see docs/file-formats.md): the layout font
    // the shaper shapes complex-script runs with. The shaper loads it on first
    // use and drops it in releaseResidentCaches().
    uint32_t shapingBlobOffset = 0;
    uint32_t shapingBlobLength = 0;
    uint32_t shapingBlobKey = 0;  // content hash from the section header
    ComplexShaper* shaper = nullptr;

    // The EpdFont whose data pointer we manage
    EpdFont epdFont{&stubData};
  };

  // One record per style the file has, allocated once per load: the EpdFont pointers handed to the
  // renderer stay valid until the font is unloaded.
  std::unique_ptr<PerStyle[]> styles_;
  // Array slot plus one for each style id; zero means the file has no such style.
  uint8_t styleSlots_[MAX_STYLES] = {};
  PerStyle& styleData(uint8_t style) { return styles_[styleSlots_[style] - 1]; }
  const PerStyle& styleData(uint8_t style) const { return styles_[styleSlots_[style] - 1]; }
  uint8_t styleCount_ = 0;

  char filePath_[128] = {};

  // Overflow context: glyphMissHandler needs to know which style it's serving
  struct OverflowContext {
    SdCardFont* self;
    uint8_t styleIdx;
  };
  OverflowContext overflowCtx_[MAX_STYLES] = {};

  // Shared on-demand overflow buffer (ring buffer of glyphs loaded via glyphMissHandler).
  //
  // Sized against the working set, not "a few spare slots". A chapter build runs with the mini
  // font cache deliberately released (the layout needs that heap), so EVERY glyph measurement
  // during layout comes through here. At 8 slots a single line of Latin text overflows the ring,
  // so each re-measure of the same run reloads every character from SD: measured on device while
  // laying out one page, 548 loads for 82 distinct codepoints -- U+0020 alone read 164 times --
  // costing ~6s of the ~7s before the page appeared.
  //
  // The larger ring also CHURNS LESS heap, not more: a miss on a full ring frees the evicted
  // bitmap and allocates a new one, so 8 slots meant ~550 alloc/free pairs of similar sizes per
  // page, which is exactly the pattern that shreds the largest contiguous block. Steady-state
  // cost is 48 entries x 28 bytes = 1.3KB per loaded font (one or two are loaded) plus the
  // resident bitmaps, which for a body-text size are tens to a few hundred bytes each.
  static constexpr uint32_t OVERFLOW_CAPACITY = 48;
  struct OverflowEntry {
    EpdGlyph glyph{};
    uint8_t* bitmap = nullptr;
    uint32_t codepoint = 0;
    uint8_t styleIdx = 0;
  };
  // Hard ceiling on the bitmap bytes the ring may hold, independent of slot count: 48 slots of
  // large CJK glyphs are several times 48 slots of Latin, and this cache fills during a chapter
  // build, the tightest heap moment on the device.
  //
  // Set from what the measurement justified, not from what the slots could hold. The thrash this
  // ring fixes was a Latin working set of ~48 glyphs totalling roughly 3KB, so 4KB keeps the
  // whole win while capping growth over the old 8-slot ring at about 3KB per loaded font.
  //
  // 12KB was tried, to let the 48 slots bind first for a CJK working set, and reverted: during a
  // vertical section build the ring holds its bytes while the layout is competing for the same
  // heap, and the extra 8KB pushed maxAlloc down to ~3KB mid-build, which brought back the
  // emergency page splits (70 of them, pages ending at ~100 of 207 glyphs). A full ring wipe and
  // some repeated SD reads cost time; sparse pages cost the reader's text.
  static constexpr uint32_t OVERFLOW_BYTE_BUDGET = 4 * 1024;
  OverflowEntry overflow_[OVERFLOW_CAPACITY] = {};
  uint32_t overflowCount_ = 0;
  uint32_t overflowNext_ = 0;
  uint32_t overflowBytes_ = 0;  // sum of dataLength over the occupied slots
  // Lifetime count of on-demand loads, for the periodic line in the miss path. Never reset: a
  // count that climbs steeply while one page renders is what a thrashing ring looks like.
  uint32_t overflowLoads_ = 0;
  // Codepoints already reported as absent from this font, to keep the miss path from logging the
  // same character once per measure and once per draw for every occurrence on the page. A set, not
  // one slot: a miss is retried as U+FFFD, so the calls ALTERNATE and a single-entry memo matched
  // nothing (104 lines for two codepoints).
  static constexpr uint32_t MISSING_REPORTED_SLOTS = 8;
  uint32_t missingReported_[MISSING_REPORTED_SLOTS] = {};
  uint32_t missingReportedNext_ = 0;
  bool noteMissingCodepoint(uint32_t codepoint);

  // Compact advance-only table for layout measurement (per-style).
  // Built by buildAdvanceTable(), queried by getAdvance().
  struct AdvanceEntry {
    uint32_t codepoint;
    uint16_t advanceX;  // 12.4 fixed-point
  };
  // Per-style advance table. Sorted by codepoint for binary lookup.
  // Bounded to ADVANCE_CACHE_LIMIT entries; persists across layout passes
  // (across calls to clearCache()) so repeated indexing of the same font
  // amortizes SD reads. Cleared only on font unload or clearPersistentCache().
  // 1536, not 768: a single kanji-heavy chapter (100KB text) exceeds 768 unique codepoints,
  // and every capped-out codepoint falls back to an approximate width at layout time --
  // observed on device first as overlapping words (zero fallback), then as visibly loose
  // spacing (em fallback). 1536 entries x 8B = 12KB per active style; measurement accuracy is
  // worth that.
  static constexpr uint32_t ADVANCE_CACHE_LIMIT = 1536;
  AdvanceEntry* advanceTable_[MAX_STYLES] = {};
  // Kana and kanji are drawn on the full em in CJK fonts: one measured advance covers the
  // entire range, so layout never does per-kanji SD reads (a chapter has thousands of unique
  // kanji vs one 18-byte read). 0 = not yet measured.
  uint16_t fullWidthAdvance_[MAX_STYLES] = {};
  static bool isUniformFullWidth(uint32_t cp) {
    return (cp >= 0x3041 && cp <= 0x30FF)      // hiragana + katakana
           || (cp >= 0x3400 && cp <= 0x4DBF)   // CJK ext A
           || (cp >= 0x4E00 && cp <= 0x9FFF)   // CJK unified
           || (cp >= 0xF900 && cp <= 0xFAFF);  // CJK compat
  }
  uint32_t advanceTableSize_[MAX_STYLES] = {};
  bool advanceTableLookup(uint8_t styleIdx, uint32_t codepoint, uint16_t* outAdvance) const;
  // Merge sortedNew (sorted by codepoint, no overlap with existing) into the
  // advance table for styleIdx, preserving sort order; cap-truncates the tail.
  void mergeIntoAdvanceTable(uint8_t styleIdx, const AdvanceEntry* sortedNew, uint32_t newCount);

  Stats stats_;
  uint32_t contentHash_ = 0;
  uint32_t fileSize_ = 0;  // bounds glyph bitmap offsets (glyphEntryValid)
  uint8_t corruptGlyphsLogged_ = 0;
  static inline std::atomic<bool> corruptGlyphNotice_{false};
  bool loaded_ = false;

  // Per-style helpers
  void freeStyleMiniData(PerStyle& s);
  // Per-scope variant: drop the page's data, keep the allocations (see the
  // PerStyle comment). May escalate to freeStyleMiniData under heap pressure
  // or sustained underuse.
  void resetStyleMiniData(PerStyle& s);
  void freeStyleAll(PerStyle& s);
  void freeStyleKernLigatureData(PerStyle& s);
  void freeStyleMiniKern(PerStyle& s);
  bool loadStyleKernLigatureData(PerStyle& s);
  bool buildMiniKernMatrix(PerStyle& s, const uint32_t* codepoints, uint32_t cpCount);
  // Steps of buildMiniKernMatrix().
  struct PageKernClasses;
  static void collectPageKernClasses(const PerStyle& s, const uint32_t* codepoints, uint32_t cpCount,
                                     PageKernClasses& classes);
  static void fillMiniKernClasses(PerStyle& s, const uint32_t* codepoints, uint32_t cpCount,
                                  const PageKernClasses& classes, uint16_t& leftEntries, uint16_t& rightEntries);
  // Caller holds fontFileMutex_. On failure the mini kern tables are freed.
  bool readMiniKernMatrix(HalFile& file, PerStyle& s, const PageKernClasses& classes);
  void applyKernLigaturePointers(PerStyle& s, EpdFontData& data) const;
  void applyGlyphMissCallback(uint8_t styleIdx);
  int32_t findGlobalGlyphIndex(const PerStyle& s, uint32_t codepoint) const;
  static int32_t findPackedGlyphIndex(const PerStyle& s, uint32_t codepoint);
  // Drops this style's reference to its interval table and frees the table with the last one.
  static void releaseIntervals(PerStyle& s);
  // False for a glyph entry the file cannot back (a corrupt .cpfont): its data length must be the
  // packed size of its pixels and its bitmap must lie inside the file. Logs the first few per font.
  bool glyphEntryValid(const PerStyle& s, const EpdGlyph& glyph, uint32_t codepoint);
  // A corrupt entry, drawn as nothing at the font's full-width advance.
  EpdGlyph blankGlyph(uint8_t styleIdx) const;
  // A resident interval table in whichever form it was loaded (see releaseIntervals()).
  struct IntervalView {
    const EpdUnicodeInterval* full = nullptr;
    const PerStyle::BmpInterval16* bmp = nullptr;
    const uint8_t* packed = nullptr;
    uint32_t residentCount = 0;
  };
  // `entry` is a shared-table registry entry (SdCardFont.cpp).
  static IntervalView viewOf(const void* entry);
  // Resident run `j` of `o`. A packed table is read in order through `cursor`, so callers
  // ask for j = 0, 1, 2, ... False past the resident runs.
  static bool residentRecord(const IntervalView& o, uint32_t j, PerStyle::PackCursor& cursor, EpdUnicodeInterval& out);

  // Steps of load(), in order. One that returns false has freed every style: touch no PerStyle after it.
  bool readFileHeader(HalFile& file, bool& is2Bit, uint32_t& hash);
  // `shapingOffsets` has MAX_STYLES entries, by style id.
  bool readStyleTocEntry(HalFile& file, uint8_t tocIndex, bool is2Bit, uint32_t& hash, uint32_t* shapingOffsets);
  bool loadStyleIntervals(HalFile& file, uint8_t styleIdx);
  void initLoadedStyle(HalFile& file, uint8_t styleIdx, uint32_t shapingOffset);
  void logLoadedStyles(const char* path) const;

  // Steps of loadStyleIntervals(). The caller holds the registry lock for the first two.
  // validateIntervals() also sets the resident and above-BMP counts in `s`. It and the read steps
  // expect `file` at the first interval record.
  struct IntervalScan {
    uint32_t packedBytes = 0;      // size of the table in packed form
    uint16_t shareCandidates = 0;  // registry slots whose table matches every record so far
    bool canUseBmp16 = false;
  };
  bool validateIntervals(HalFile& file, PerStyle& s, uint8_t styleIdx, IntervalScan& scan);
  static bool shareIntervals(PerStyle& s, uint8_t styleIdx, const IntervalScan& scan, bool usePacked);
  bool readPackedIntervals(HalFile& file, PerStyle& s, uint8_t styleIdx, uint32_t packedBytes, uint32_t packBlockCount);
  bool readBmpIntervals(HalFile& file, PerStyle& s, uint8_t styleIdx);
  bool readFullIntervals(HalFile& file, PerStyle& s, uint8_t styleIdx);
  static void registerIntervals(const PerStyle& s);

  int fetchAdvancesForCodepoints(uint32_t* codepoints, uint32_t cpCount, uint8_t styleMask);
  int prewarmStyle(uint8_t styleIdx, const uint32_t* codepoints, uint32_t cpCount, bool metadataOnly, bool loadKernLig,
                   bool accumulate);

  // Steps of prewarm().
  uint32_t prewarmCodepointBudget(uint8_t styleMask) const;
  // Fills `codepoints` (MAX_PAGE_GLYPHS entries) and returns how many it wrote.
  static uint32_t collectPrewarmCodepoints(TextGetter getter, const void* ctx, uint32_t textCount, uint32_t cpBudget,
                                           uint32_t* codepoints);
  void addLigatureOutputs(uint8_t styleMask, uint32_t* codepoints, uint32_t& cpCount);
  // After PREWARM_ARENA_TOO_LARGE: prewarms the longest prefix that fits. Returns the missed glyph count.
  int prewarmLargestFit(uint8_t styleIdx, const uint32_t* codepoints, uint32_t cpCount, bool metadataOnly,
                        bool loadKernLig, bool accumulate);

  // Steps of prewarmStyle(). A read step that returns false has freed the style's mini data.
  struct CpGlyphMapping;
  bool residentMiniCovers(const PerStyle& s, const uint32_t* codepoints, uint32_t cpCount, int& missed) const;
  void addKernToResidentMini(PerStyle& s, uint8_t styleIdx, const uint32_t* codepoints, uint32_t cpCount);
  void releaseUnderusedMini(PerStyle& s);
  // Points `codepoints` at the returned buffer when the merge is used; keep that buffer alive with it.
  // May free the resident mini data (low heap) or clear `metadataOnly` (its bitmaps stay needed).
  std::unique_ptr<uint32_t[]> mergeResidentCodepoints(PerStyle& s, const uint32_t*& codepoints, uint32_t& cpCount,
                                                      bool& metadataOnly);
  static void buildMiniIntervals(PerStyle& s, const CpGlyphMapping* mappings, uint32_t validCount);
  bool readMiniGlyphs(HalFile& file, PerStyle& s, uint8_t styleIdx, const CpGlyphMapping* mappings,
                      const uint32_t* readOrder, uint32_t validCount, uint32_t& seekCount);
  // TooLarge: the style's mini data is freed.
  // MetadataFreed: the bitmap is reserved, but the glyph metadata is gone and the file closed; prewarm again.
  enum class ArenaStatus : uint8_t { Ready, TooLarge, MetadataFreed };
  // Frees `readOrder` before the bitmap grows, so the caller may have to rebuild it.
  ArenaStatus prepareMiniBitmap(HalFile& file, PerStyle& s, uint8_t styleIdx, std::unique_ptr<uint32_t[]>& readOrder,
                                uint32_t totalBitmapSize);
  bool readMiniBitmaps(HalFile& file, PerStyle& s, uint8_t styleIdx, const uint32_t* readOrder, uint32_t validCount,
                       uint32_t& seekCount);
  void publishMiniData(PerStyle& s, uint8_t styleIdx, bool withKernLig);

  // Global helpers
  void freeAll();
  // Shared read handle for the per-glyph hot paths (overflow miss, mini kern matrix). A
  // fresh openFileForRead costs ~5-8ms of FAT walk per call -- the dominant cost of
  // mid-build early renders, which miss on nearly every glyph. Opened lazily, closed in
  // freeAll() and on any read failure (so an SD hiccup gets a clean reopen).
  //
  // fontFileMutex_ makes each seek+read SEQUENCE atomic: HalFile's storage mutex only
  // serializes individual calls, and while the RenderLock serializes the known callers
  // today (render task draws; loop-task build ticks hold the RenderLock), that invariant
  // is implicit -- a background path measuring text while the render task resolves a miss
  // would interleave seeks and read the wrong offsets. Uncontended take is ~1us, nothing
  // against the SD reads it guards. Lock order: fontFileMutex_ -> storage mutex (inside
  // HalFile); nothing takes them in the other order.
  mutable HalFile fontFile_;
  mutable SemaphoreHandle_t fontFileMutex_ = nullptr;
  bool ensureFontFile() const;
  struct FontFileLock {
    SemaphoreHandle_t m;
    explicit FontFileLock(SemaphoreHandle_t mutex) : m(mutex) {
      if (m) xSemaphoreTake(m, portMAX_DELAY);
    }
    ~FontFileLock() {
      if (m) xSemaphoreGive(m);
    }
  };
  void clearOverflow();
  static void computeStyleFileOffsets(PerStyle& s, uint32_t baseOffset);

  // Static callback for EpdFontData::glyphMissHandler (per-style via OverflowContext)
  static const EpdGlyph* onGlyphMiss(void* ctx, uint32_t codepoint);

  // Static callback for EpdFontData::shapeHandler (per-style via OverflowContext).
  static bool onShape(void* ctx, const char* utf8, std::string* out);
  // ComplexShaper::BlobLoader: maps or reads this style's layout font.
  static bool loadShapingBlob(void* ctx, ComplexShaper::Blob* out);
  // Reads and validates the shaping section header of style `styleIdx`.
  bool loadShapingSection(HalFile& file, uint8_t styleIdx, uint32_t sectionOffset);

  // Static callback for EpdFontData::coverageHandler: answers hasCodepoint()
  // from the RAM-resident full interval table, without SD I/O.
  static bool onCoverageQuery(void* ctx, uint32_t codepoint);
};
