#include "SdCardFont.h"

#include <FontPsram.h>  // PSRAM-preferring resident buffers (font memory lift)
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <memory>

#include "ComplexShaper.h"
#include "EpdFontFamily.h"
#include "FlashBlobCache.h"
#include "ShapingTokens.h"

// Resident SD-font buffers (glyph/kern arenas, interval + advance tables, the
// overflow ring) are placed in PSRAM when the board has it — freeing scarce
// internal SRAM — via these helpers. On a no-PSRAM board they fall back to the
// same internal heap `new[]`/`delete[]` used before, so behavior (and the
// fragmentation-avoidance logic below) is unchanged there. Every buffer routed
// through psramNewArray MUST be released with psramDeleteArray.
using freeink::font::psramDeleteArray;
using freeink::font::psramNewArray;

static_assert(sizeof(EpdGlyph) == 16, "EpdGlyph must be 16 bytes to match .cpfont file layout");
static_assert(sizeof(EpdUnicodeInterval) == 12, "EpdUnicodeInterval must be 12 bytes to match .cpfont file layout");
static_assert(sizeof(EpdKernClassEntry) == 3, "EpdKernClassEntry must be 3 bytes to match .cpfont file layout");
static_assert(sizeof(EpdLigaturePair) == 8, "EpdLigaturePair must be 8 bytes to match .cpfont file layout");

namespace {
// Varints for the packed interval table: 7 bits per byte, low bits first. Its values are BMP
// codepoint gaps and run lengths, so never more than 3 bytes.
uint32_t varintSize(const uint32_t v) { return v < 0x80 ? 1 : v < 0x4000 ? 2 : 3; }
uint8_t* writeVarint(uint8_t* p, uint32_t v) {
  while (v >= 0x80) {
    *p++ = static_cast<uint8_t>(v | 0x80);
    v >>= 7;
  }
  *p++ = static_cast<uint8_t>(v);
  return p;
}
uint32_t readVarint(const uint8_t*& p) {
  uint32_t v = 0;
  for (uint32_t shift = 0;; shift += 7) {
    const uint8_t b = *p++;
    v |= static_cast<uint32_t>(b & 0x7F) << shift;
    if ((b & 0x80) == 0) return v;
  }
}

// FNV-1a hash for content-based font ID generation
constexpr uint32_t FNV_OFFSET = 2166136261u;
constexpr uint32_t FNV_PRIME = 16777619u;

uint32_t fnv1a(const uint8_t* data, size_t len, uint32_t hash = FNV_OFFSET) {
  for (size_t i = 0; i < len; i++) {
    hash ^= data[i];
    hash *= FNV_PRIME;
  }
  return hash;
}

// .cpfont magic bytes
constexpr char CPFONT_MAGIC[8] = {'C', 'P', 'F', 'O', 'N', 'T', '\0', '\0'};
// CPFONT_VERSION is defined as a #define in SdCardFont.h so it can be
// stringified into FONT_MANIFEST_URL.
constexpr uint32_t HEADER_SIZE = 32;
constexpr uint32_t STYLE_TOC_ENTRY_SIZE = 32;

// Helper to read little-endian values from byte buffer
inline uint16_t readU16(const uint8_t* p) { return p[0] | (p[1] << 8); }
inline int16_t readI16(const uint8_t* p) { return static_cast<int16_t>(p[0] | (p[1] << 8)); }
inline uint32_t readU32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24); }

// Walks a null-terminated UTF-8 string and appends each unique codepoint to
// codepoints[0..cpCount-1] via O(n²) dedup.  Returns true if the buffer
// reached maxCount (cap hit), false if all codepoints fit.
bool collectUniqueCodepoints(const char* text, uint32_t* codepoints, uint32_t& cpCount, uint32_t maxCount) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
  while (*p) {
    uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0) break;
    // Shaped text carries its own advances; no token needs a table entry.
    if (shaping::isGlyphToken(cp) || shaping::isPositionToken(cp)) continue;
    // Small caps measures a lowercase letter by its capital (GfxRenderer smallCapCodepoint), which
    // the text itself may never contain: without it the capital measured 0 and words overlapped.
    const uint32_t upper = utf8SmallCapsUpper(cp);
    for (const uint32_t c : {cp, upper}) {
      if (std::find(codepoints, codepoints + cpCount, c) != codepoints + cpCount) continue;
      if (cpCount >= maxCount) return true;
      codepoints[cpCount++] = c;
    }
  }
  return false;
}

// resetStyleMiniData retention bounds (see the PerStyle comment in the header).
constexpr size_t MINI_RETAIN_MIN_FREE_HEAP = 40 * 1024;
constexpr uint8_t MINI_UNDERUSE_RUNS_BEFORE_FREE = 3;
// Working headroom left outside the mini bitmap arena's single contiguous block.
constexpr uint32_t PREWARM_MAX_ALLOC_RESERVE = 4 * 1024;
// Free heap a bitmap arena must leave behind for the arena's own metadata, the
// page draw and on-demand overflow glyph loads. A larger arena is refused so the
// caller retries with fewer glyphs.
constexpr uint32_t PREWARM_MIN_FREE_AFTER_ARENA = 16 * 1024;

bool arenaLeavesHeadroom(uint32_t arenaBytes) {
  // With PSRAM the arena comes from PSRAM, so internal free heap does not limit it.
  if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= arenaBytes && arenaBytes > 0) return true;
  const uint32_t freeHeap = ESP.getFreeHeap();
  return freeHeap > arenaBytes && freeHeap - arenaBytes >= PREWARM_MIN_FREE_AFTER_ARENA;
}

// Keep-if-fits buffer reuse: only reallocate when the needed size exceeds the
// current capacity. Freeing + reallocating slightly different sizes every page
// turn punches non-coalescing holes in the heap (the freed block rarely fits the
// next page's need), eroding the largest contiguous block all session. With
// reuse, capacities converge on the book's max page after a few turns and page
// turns stop touching the allocator. Only three small instantiations exist
// (interval/glyph/byte arrays), so template bloat is negligible.
template <typename T, typename CapT>
bool ensureArrayCapacity(T*& buf, CapT& capacity, const uint32_t needed) {
  if (buf && capacity >= needed) return true;
  psramDeleteArray(buf);
  buf = psramNewArray<T>(needed > 0 ? needed : 1);
  capacity = buf ? static_cast<CapT>(needed) : 0;
  return buf != nullptr;
}

// Interval tables are shared by content across every loaded SdCardFont. The styles of one file and
// the sizes of one family almost always cover the same codepoints, and on a broad CJK font each
// copy is tens of KB. An entry is one resident table in whichever form it was loaded (full,
// compact BMP or packed); the arrays belong to the registry and go with the last reference.
struct SharedIntervals {
  const void* full = nullptr;    // EpdUnicodeInterval[]
  const void* bmp = nullptr;     // PerStyle::BmpInterval16[]
  const void* packed = nullptr;  // uint8_t[] varint runs
  const void* blocks = nullptr;  // PerStyle::PackBlock[] for `packed`
  uint32_t residentCount = 0;
  uint32_t packBlockCount = 0;
  uint32_t packedBytes = 0;
  uint16_t refs = 0;
  const void* key() const { return packed ? packed : bmp ? bmp : full; }
};
constexpr size_t MAX_SHARED_INTERVALS = 16;
SharedIntervals sharedIntervals[MAX_SHARED_INTERVALS];

// Fonts load on the main task and on the render task (the word-lookup fallback), and activity
// onEnter() runs without RenderLock. A table freed by one task while the other compares against it
// would be read after free, so the registry has its own lock. It guards the registry only: callers
// still owe RenderLock for changes to the font maps. Recursive, because load()'s error paths free
// styles while the loading style holds it.
class RegistryLock {
 public:
  RegistryLock() {
    static StaticSemaphore_t storage;
    static SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutexStatic(&storage);
    mutex_ = mutex;
    xSemaphoreTakeRecursive(mutex_, portMAX_DELAY);
  }
  ~RegistryLock() { unlock(); }
  void unlock() {
    if (mutex_) xSemaphoreGiveRecursive(mutex_);
    mutex_ = nullptr;
  }
  RegistryLock(const RegistryLock&) = delete;
  RegistryLock& operator=(const RegistryLock&) = delete;

 private:
  SemaphoreHandle_t mutex_;
};

}  // namespace

SdCardFont::~SdCardFont() {
  freeAll();
  if (fontFileMutex_) vSemaphoreDelete(fontFileMutex_);
}

// --- Per-style free/cleanup ---

void SdCardFont::freeStyleMiniData(PerStyle& s) {
  psramDeleteArray(s.miniIntervals);
  s.miniIntervals = nullptr;
  psramDeleteArray(s.miniGlyphs);
  s.miniGlyphs = nullptr;
  psramDeleteArray(s.miniBitmap);
  s.miniBitmap = nullptr;
  s.miniIntervalCount = 0;
  s.miniGlyphCount = 0;
  s.miniIntervalCapacity = 0;
  s.miniGlyphCapacity = 0;
  s.miniBitmapCapacity = 0;
  s.miniBitmapUsed = 0;
  s.miniUnderuseRuns = 0;
  freeStyleMiniKern(s);
  memset(&s.miniData, 0, sizeof(s.miniData));
  s.epdFont.data = &s.stubData;
}

void SdCardFont::resetStyleMiniData(PerStyle& s) {
  // Retention is a bet that the next scope needs similar data. Don't hold it
  // when the heap is tight: the arenas are rebuildable for one page's worth of
  // allocations, and this floor keeps retained fonts out of the way of section
  // builds and the render path's own floors.
  if (ESP.getFreeHeap() < MINI_RETAIN_MIN_FREE_HEAP) {
    freeStyleMiniData(s);
    return;
  }
  // Data (intervals/glyphs/bitmaps/kern) deliberately survives the scope: the
  // next prewarm subset-checks against it, which is what lets the idle prewarm
  // of page N+1 serve the actual page turn with zero SD reads.
}

void SdCardFont::freeStyleKernLigatureData(PerStyle& s) {
  // Both font views borrow the resident ligature table.
  s.stubData.ligaturePairs = nullptr;
  s.stubData.ligaturePairCount = 0;
  s.miniData.ligaturePairs = nullptr;
  s.miniData.ligaturePairCount = 0;
  psramDeleteArray(s.kernLeftClasses);
  s.kernLeftClasses = nullptr;
  psramDeleteArray(s.kernRightClasses);
  s.kernRightClasses = nullptr;
  psramDeleteArray(s.ligaturePairs);
  s.ligaturePairs = nullptr;
  s.kernLigLoaded = false;
  // Both font-data views alias ligaturePairs directly (the stub always, retained miniData
  // when the hysteresis kept it), so clear the mirrors with the array or they dangle. They
  // are re-pointed by the next loadStyleKernLigatureData / applyKernLigaturePointers; until
  // then renders simply see no ligatures.
  s.stubData.ligaturePairs = nullptr;
  s.stubData.ligaturePairCount = 0;
  s.miniData.ligaturePairs = nullptr;
  s.miniData.ligaturePairCount = 0;
}

void SdCardFont::freeStyleMiniKern(PerStyle& s) {
  psramDeleteArray(s.miniKernLeftClasses);
  s.miniKernLeftClasses = nullptr;
  psramDeleteArray(s.miniKernRightClasses);
  s.miniKernRightClasses = nullptr;
  psramDeleteArray(s.miniKernMatrix);
  s.miniKernMatrix = nullptr;
  s.miniKernLeftEntryCount = 0;
  s.miniKernRightEntryCount = 0;
  s.miniKernLeftClassCount = 0;
  s.miniKernRightClassCount = 0;
  s.miniKernLeftCapacity = 0;
  s.miniKernRightCapacity = 0;
  s.miniKernMatrixCapacity = 0;
  s.miniKernBuilt = false;
}

void SdCardFont::releaseIntervals(PerStyle& s) {
  RegistryLock lock;
  const void* table = s.intervalsArePacked  ? static_cast<const void*>(s.packedIntervals)
                      : s.intervalsAreBmp16 ? static_cast<const void*>(s.bmpIntervals)
                                            : static_cast<const void*>(s.fullIntervals);
  // A table the full registry could not take is this style's alone.
  bool lastReference = true;
  for (auto& entry : sharedIntervals) {
    if (!table || entry.key() != table) continue;
    lastReference = --entry.refs == 0;
    if (lastReference) entry = SharedIntervals{};
    break;
  }
  if (lastReference) {
    // Each table goes back to the allocator it came from: fullIntervals through the font
    // allocator (psramNewArray), the other forms through new[]. Crossing them is undefined.
    psramDeleteArray(s.fullIntervals);
    delete[] s.bmpIntervals;
    delete[] s.packedIntervals;
    delete[] s.packBlocks;
  }
  s.fullIntervals = nullptr;
  s.bmpIntervals = nullptr;
  s.packedIntervals = nullptr;
  s.packBlocks = nullptr;
  s.packBlockCount = 0;
  s.packedBytes = 0;
  s.intervalsArePacked = false;
  s.intervalsAreBmp16 = false;
}

void SdCardFont::freeStyleAll(PerStyle& s) {
  freeStyleMiniData(s);
  releaseIntervals(s);
  s.residentIntervalCount = 0;
  s.tailIntervalCount = 0;
  s.tailIntervalFileOffset = 0;
  freeStyleKernLigatureData(s);
  delete s.shaper;
  s.shaper = nullptr;
  s.shapingBlobOffset = 0;
  s.shapingBlobLength = 0;
  s.shapingBlobKey = 0;
}

// --- Global free/cleanup ---

bool SdCardFont::ensureFontFile() const {
  if (fontFile_.isOpen()) return true;
  return Storage.openFileForRead("SDCF", filePath_, fontFile_);
}

void SdCardFont::freeAll() {
  if (fontFile_.isOpen()) fontFile_.close();
#ifdef BOARD_HAS_PSRAM
  bitmapReadBuffer_.reset();
#endif
  clearOverflow();
  clearPersistentCache();
  for (uint8_t i = 0; i < styleCount_; i++) {
    freeStyleAll(styles_[i]);
  }
  styles_.reset();
  memset(styleSlots_, 0, sizeof(styleSlots_));
  styleCount_ = 0;
  contentHash_ = 0;
  loaded_ = false;
}

// True the first time a codepoint is seen missing, false for repeats still in the ring.
bool SdCardFont::noteMissingCodepoint(const uint32_t codepoint) {
  for (const uint32_t seen : missingReported_) {
    if (seen == codepoint) return false;
  }
  missingReported_[missingReportedNext_] = codepoint;
  missingReportedNext_ = (missingReportedNext_ + 1) % MISSING_REPORTED_SLOTS;
  return true;
}

void SdCardFont::clearOverflow() {
  for (uint32_t i = 0; i < overflowCount_; i++) {
    psramDeleteArray(overflow_[i].bitmap);
    overflow_[i].bitmap = nullptr;
    overflow_[i].codepoint = 0;
  }
  overflowCount_ = 0;
  overflowNext_ = 0;
  overflowBytes_ = 0;
}

// --- Per-style kern/ligature ---

void SdCardFont::applyKernLigaturePointers(PerStyle& s, EpdFontData& data) const {
  // Kern data uses the per-page mini tables (renumbered class IDs). The full
  // kern matrix is never resident — see PerStyle::miniKernMatrix comment.
  data.kernLeftClasses = s.miniKernLeftClasses;
  data.kernRightClasses = s.miniKernRightClasses;
  // Packed class maps and dense matrix, as stored in the .cpfont and mapped in place; the split
  // and sparse forms are built-in only. Set explicitly rather than relying on the caller's
  // initialisation: getKerning() picks the representation by which pointer is non-null.
  data.kernLeftCodepoints = nullptr;
  data.kernLeftClassIds = nullptr;
  data.kernRightCodepoints = nullptr;
  data.kernRightClassIds = nullptr;
  data.kernRowOffsets = nullptr;
  data.kernSparseCols = nullptr;
  data.kernSparseValues = nullptr;
  data.kernMatrix = s.miniKernMatrix;
  data.kernLeftEntryCount = s.miniKernLeftEntryCount;
  data.kernRightEntryCount = s.miniKernRightEntryCount;
  data.kernLeftClassCount = s.miniKernLeftClassCount;
  data.kernRightClassCount = s.miniKernRightClassCount;
  // Ligatures are small (typically < 1KB) so they stay resident.
  data.ligaturePairs = s.ligaturePairs;
  data.ligaturePairCount = s.header.ligaturePairCount;
}

bool SdCardFont::loadStyleKernLigatureData(PerStyle& s) {
  if (s.kernLigLoaded) return true;
  bool hasKern = s.header.kernLeftEntryCount > 0;
  bool hasLig = s.header.ligaturePairCount > 0;
  if (!hasKern && !hasLig) {
    s.kernLigLoaded = true;
    return true;
  }

  HalFile file;
  if (!Storage.openFileForRead("SDCF", filePath_, file)) {
    LOG_ERR("SDCF", "Failed to open .cpfont for kern/lig: %s", filePath_);
    return false;
  }

  if (hasKern) {
    // Load only the small class-lookup tables (~3KB each). The full matrix
    // (~36KB contiguous for Literata) is built per-page from SD in
    // buildMiniKernMatrix().
    s.kernLeftClasses = psramNewArray<EpdKernClassEntry>(s.header.kernLeftEntryCount);
    s.kernRightClasses = psramNewArray<EpdKernClassEntry>(s.header.kernRightEntryCount);

    if (!s.kernLeftClasses || !s.kernRightClasses) {
      LOG_ERR("SDCF", "Failed to allocate kern classes (%u+%u bytes)", s.header.kernLeftEntryCount * 3u,
              s.header.kernRightEntryCount * 3u);
      freeStyleKernLigatureData(s);
      return false;
    }

    if (!file.seekSet(s.kernLeftFileOffset)) {
      LOG_ERR("SDCF", "Failed to seek to kern data");
      freeStyleKernLigatureData(s);
      return false;
    }
    size_t leftSz = s.header.kernLeftEntryCount * sizeof(EpdKernClassEntry);
    size_t rightSz = s.header.kernRightEntryCount * sizeof(EpdKernClassEntry);
    if (file.read(reinterpret_cast<uint8_t*>(s.kernLeftClasses), leftSz) != static_cast<int>(leftSz) ||
        file.read(reinterpret_cast<uint8_t*>(s.kernRightClasses), rightSz) != static_cast<int>(rightSz)) {
      LOG_ERR("SDCF", "Failed to read kern classes");
      freeStyleKernLigatureData(s);
      return false;
    }
    // An ID past the matrix would index outside it; treat such entries as unkerned.
    for (uint16_t i = 0; i < s.header.kernLeftEntryCount; i++) {
      if (s.kernLeftClasses[i].classId > s.header.kernLeftClassCount) s.kernLeftClasses[i].classId = 0;
    }
    for (uint16_t i = 0; i < s.header.kernRightEntryCount; i++) {
      if (s.kernRightClasses[i].classId > s.header.kernRightClassCount) s.kernRightClasses[i].classId = 0;
    }
  }

  if (hasLig) {
    s.ligaturePairs = psramNewArray<EpdLigaturePair>(s.header.ligaturePairCount);
    if (!s.ligaturePairs) {
      LOG_ERR("SDCF", "Failed to allocate ligature pairs");
      freeStyleKernLigatureData(s);
      return false;
    }
    if (!file.seekSet(s.ligatureFileOffset)) {
      LOG_ERR("SDCF", "Failed to seek to ligature data");
      freeStyleKernLigatureData(s);
      return false;
    }
    size_t sz = s.header.ligaturePairCount * sizeof(EpdLigaturePair);
    if (file.read(reinterpret_cast<uint8_t*>(s.ligaturePairs), sz) != static_cast<int>(sz)) {
      LOG_ERR("SDCF", "Failed to read ligature pairs");
      freeStyleKernLigatureData(s);
      return false;
    }
  }

  s.kernLigLoaded = true;

  // Make ligatures visible to the stub (used when no mini data built yet).
  // Kern stays nullptr on the stub — it is only wired in miniData via
  // applyKernLigaturePointers() after buildMiniKernMatrix() runs.
  s.stubData.ligaturePairs = s.ligaturePairs;
  s.stubData.ligaturePairCount = s.header.ligaturePairCount;

  LOG_DBG("SDCF", "Kern classes + lig loaded: kernL=%u, kernR=%u, ligs=%u", s.header.kernLeftEntryCount,
          s.header.kernRightEntryCount, s.header.ligaturePairCount);
  return true;
}

// --- Per-page mini kern matrix ---

// Local copy of EpdFont.cpp's lookupKernClass (that one is file-static there).
// Returns the 1-based class ID for `cp`, or 0 if the codepoint has no kerning class.
static uint8_t miniLookupKernClass(const EpdKernClassEntry* entries, uint16_t count, uint32_t cp) {
  if (!entries || count == 0 || cp > 0xFFFF) return 0;
  const auto target = static_cast<uint16_t>(cp);
  const auto* end = entries + count;
  const auto it =
      std::lower_bound(entries, end, target, [](const EpdKernClassEntry& e, uint16_t v) { return e.codepoint < v; });
  return (it != end && it->codepoint == target) ? it->classId : 0;
}

// Dense numbering (1-based) of the kern classes one page uses, both ways.
struct SdCardFont::PageKernClasses {
  uint8_t leftRenumber[256] = {};
  uint8_t rightRenumber[256] = {};
  uint8_t newToOldLeft[256] = {};
  uint8_t newToOldRight[256] = {};
  uint16_t numLeft = 0, numRight = 0;  // up to 255: a uint8_t loop counter would never end
};

void SdCardFont::numberPageKernClasses(const PerStyle& s, const uint32_t* codepoints, const uint32_t cpCount,
                                       PageKernClasses& classes) {
  // Mark used left/right classes via a 256-wide bitmap (class IDs are uint8_t).
  bool usedLeft[256] = {};
  bool usedRight[256] = {};
  for (uint32_t i = 0; i < cpCount; i++) {
    uint8_t lc = miniLookupKernClass(s.kernLeftClasses, s.header.kernLeftEntryCount, codepoints[i]);
    if (lc) usedLeft[lc] = true;
    uint8_t rc = miniLookupKernClass(s.kernRightClasses, s.header.kernRightEntryCount, codepoints[i]);
    if (rc) usedRight[rc] = true;
  }

  // Build renumber maps (oldClassId -> newClassId, 1-based) and
  // reverse maps (newClassId -> oldClassId) for the SD read step.
  for (int i = 1; i < 256; i++) {
    if (usedLeft[i]) {
      classes.numLeft++;
      classes.leftRenumber[i] = static_cast<uint8_t>(classes.numLeft);
      classes.newToOldLeft[classes.numLeft] = static_cast<uint8_t>(i);
    }
    if (usedRight[i]) {
      classes.numRight++;
      classes.rightRenumber[i] = static_cast<uint8_t>(classes.numRight);
      classes.newToOldRight[classes.numRight] = static_cast<uint8_t>(i);
    }
  }
}

void SdCardFont::fillMiniKernClasses(PerStyle& s, const uint32_t* codepoints, const uint32_t cpCount,
                                     const PageKernClasses& classes, uint16_t& leftEntries, uint16_t& rightEntries) {
  // `codepoints` is already sorted (see prewarm()) so the output is sorted by
  // codepoint — required for binary search in lookupKernClass during render.
  uint16_t lIdx = 0, rIdx = 0;
  for (uint32_t i = 0; i < cpCount; i++) {
    uint32_t cp = codepoints[i];
    if (cp > 0xFFFF) continue;  // kern class entries are uint16_t
    uint8_t lc = miniLookupKernClass(s.kernLeftClasses, s.header.kernLeftEntryCount, cp);
    if (lc) {
      s.miniKernLeftClasses[lIdx].codepoint = static_cast<uint16_t>(cp);
      s.miniKernLeftClasses[lIdx].classId = classes.leftRenumber[lc];
      lIdx++;
    }
    uint8_t rc = miniLookupKernClass(s.kernRightClasses, s.header.kernRightEntryCount, cp);
    if (rc) {
      s.miniKernRightClasses[rIdx].codepoint = static_cast<uint16_t>(cp);
      s.miniKernRightClasses[rIdx].classId = classes.rightRenumber[rc];
      rIdx++;
    }
  }
  leftEntries = lIdx;
  rightEntries = rIdx;
}

bool SdCardFont::readMiniKernMatrix(HalFile& file, PerStyle& s, const PageKernClasses& classes) {
  const uint16_t numLeft = classes.numLeft;
  const uint16_t numRight = classes.numRight;

  // Fast path: pull the whole matrix in ONE seek+read and slice rows from RAM.
  // The per-row loop below costs one HalFile round-trip (mutex + seek + ~200B
  // read) per used left class -- measured on an X3 device log at ~150ms per
  // page turn for a 26-row page, vs ~10ms for one contiguous read of the full
  // 148x107 (~16KB) matrix. The buffer is transient (freed before return) and
  // heap-gated: on a tight heap the row loop still works, so this is a pure
  // speedup, never a new failure mode.
  const uint32_t fullMatrixBytes = static_cast<uint32_t>(s.header.kernLeftClassCount) * s.header.kernRightClassCount;
  constexpr uint32_t FULL_MATRIX_READ_CAP = 24 * 1024;
  std::unique_ptr<int8_t[]> fullBuf;
  if (fullMatrixBytes > 0 && fullMatrixBytes <= FULL_MATRIX_READ_CAP &&
      ESP.getMaxAllocHeap() >= fullMatrixBytes + 8 * 1024) {
    fullBuf.reset(new (std::nothrow) int8_t[fullMatrixBytes]);
  }
  if (fullBuf && file.seekSet(s.kernMatrixFileOffset) &&
      file.read(reinterpret_cast<uint8_t*>(fullBuf.get()), fullMatrixBytes) == static_cast<int>(fullMatrixBytes)) {
    for (uint16_t newL = 1; newL <= numLeft; newL++) {
      const int8_t* row = fullBuf.get() + (classes.newToOldLeft[newL] - 1u) * s.header.kernRightClassCount;
      int8_t* miniRow = s.miniKernMatrix + (newL - 1u) * numRight;
      for (uint16_t newR = 1; newR <= numRight; newR++) {
        miniRow[newR - 1] = row[classes.newToOldRight[newR] - 1u];
      }
    }
  } else {
    fullBuf.reset();  // failed alloc/read: fall back to per-row round-trips
    std::unique_ptr<int8_t[]> rowBuf(new (std::nothrow) int8_t[s.header.kernRightClassCount]);
    if (!rowBuf) {
      LOG_ERR("SDCF", "Failed to allocate row buffer (%u bytes)", s.header.kernRightClassCount);
      freeStyleMiniKern(s);
      return false;
    }

    for (uint16_t newL = 1; newL <= numLeft; newL++) {
      const uint8_t oldL = classes.newToOldLeft[newL];
      const uint32_t rowFileOff = s.kernMatrixFileOffset + (oldL - 1u) * s.header.kernRightClassCount;
      if (!file.seekSet(rowFileOff)) {
        LOG_ERR("SDCF", "Failed to seek to kern row %u", oldL);
        file.close();  // clean reopen after an SD hiccup (same policy as the miss path)
        freeStyleMiniKern(s);
        return false;
      }
      if (file.read(reinterpret_cast<uint8_t*>(rowBuf.get()), s.header.kernRightClassCount) !=
          static_cast<int>(s.header.kernRightClassCount)) {
        LOG_ERR("SDCF", "Failed to read kern row %u", oldL);
        file.close();
        freeStyleMiniKern(s);
        return false;
      }
      int8_t* miniRow = s.miniKernMatrix + (newL - 1u) * numRight;
      for (uint16_t newR = 1; newR <= numRight; newR++) {
        miniRow[newR - 1] = rowBuf[classes.newToOldRight[newR] - 1u];
      }
    }
  }
  return true;
}

// Build a small per-page kern matrix containing ONLY the (leftClass, rightClass)
// pairs reachable from codepoints in the current text. Class IDs are renumbered
// to a dense 1..N range so the resulting matrix is usedLeft × usedRight (typical
// Latin page: ~25×25 bytes) instead of the font's full ~180×200 (~36KB).
//
// Correctness: EpdFont::getKerning only touches `kernLeftClasses` /
// `kernRightClasses` / `kernMatrix` / the count fields — we swap all of them to
// the mini versions together in applyKernLigaturePointers, so a codepoint not
// on this page simply returns class 0 (no kerning), which was the pre-existing
// behavior for any codepoint outside the kern classes.
bool SdCardFont::buildMiniKernMatrix(PerStyle& s, const uint32_t* codepoints, uint32_t cpCount) {
  // No freeStyleMiniKern here: it zeroed the capacities, which forced the
  // ensureArrayCapacity calls below to reallocate every page and defeated the
  // buffer reuse. Only prewarmStyle and its steps call this, and the success path
  // overwrites the contents and all four counts, so keeping the buffers is
  // safe. The early returns zero the counts (buffers kept) so a page with no
  // applicable kern pairs kerns as none instead of through the previous
  // page's tables.
  const auto resetMiniKernCounts = [&s]() {
    s.miniKernLeftEntryCount = 0;
    s.miniKernRightEntryCount = 0;
    s.miniKernLeftClassCount = 0;
    s.miniKernRightClassCount = 0;
  };
  if (!s.kernLeftClasses || !s.kernRightClasses || s.header.kernLeftEntryCount == 0 ||
      s.header.kernRightEntryCount == 0) {
    resetMiniKernCounts();
    return true;  // font has no kern classes — nothing to build
  }

  PageKernClasses classes;
  numberPageKernClasses(s, codepoints, cpCount, classes);
  const uint16_t numLeft = classes.numLeft;
  const uint16_t numRight = classes.numRight;
  if (numLeft == 0 || numRight == 0) {
    resetMiniKernCounts();
    return true;  // no kern pairs applicable on this page
  }

  // Count how many codepoint→classId entries the mini class tables need.
  // Each resident class table has one entry per kerned codepoint in the page.
  uint16_t miniLeftCount = 0;
  uint16_t miniRightCount = 0;
  for (uint32_t i = 0; i < cpCount; i++) {
    if (miniLookupKernClass(s.kernLeftClasses, s.header.kernLeftEntryCount, codepoints[i]) != 0) miniLeftCount++;
    if (miniLookupKernClass(s.kernRightClasses, s.header.kernRightEntryCount, codepoints[i]) != 0) miniRightCount++;
  }

  // Size the three mini buffers (reused across pages when they fit; the
  // per-page sizes vary by a few entries, which as free+realloc churn was punching
  // non-coalescing holes in the heap every page turn).
  const uint32_t matrixBytes = static_cast<uint32_t>(numLeft) * numRight;
  if (!ensureArrayCapacity(s.miniKernLeftClasses, s.miniKernLeftCapacity, miniLeftCount) ||
      !ensureArrayCapacity(s.miniKernRightClasses, s.miniKernRightCapacity, miniRightCount) ||
      !ensureArrayCapacity(s.miniKernMatrix, s.miniKernMatrixCapacity, matrixBytes)) {
    LOG_ERR("SDCF", "Failed to allocate mini kern (%u+%u+%u bytes)", miniLeftCount * 3u, miniRightCount * 3u,
            matrixBytes);
    freeStyleMiniKern(s);
    return false;
  }

  uint16_t leftEntries = 0;
  uint16_t rightEntries = 0;
  fillMiniKernClasses(s, codepoints, cpCount, classes, leftEntries, rightEntries);

  // Read the full matrix's rows for each used left class, keep only columns
  // for used right classes. Shared handle: this runs per page turn; the lock
  // keeps its seek+read sequences atomic against any other task using the handle.
  FontFileLock fontFileLock(fontFileMutex_);
  if (!ensureFontFile()) {
    LOG_ERR("SDCF", "Failed to open .cpfont for mini kern: %s", filePath_);
    freeStyleMiniKern(s);
    return false;
  }
  if (!readMiniKernMatrix(fontFile_, s, classes)) return false;

  s.miniKernLeftEntryCount = leftEntries;
  s.miniKernRightEntryCount = rightEntries;
  s.miniKernLeftClassCount = static_cast<uint8_t>(numLeft);
  s.miniKernRightClassCount = static_cast<uint8_t>(numRight);

  LOG_DBG("SDCF", "Built mini kern: %u×%u matrix (%u bytes, full was %u×%u = %u bytes)", numLeft, numRight, matrixBytes,
          s.header.kernLeftClassCount, s.header.kernRightClassCount,
          static_cast<uint32_t>(s.header.kernLeftClassCount) * s.header.kernRightClassCount);
  return true;
}

// --- Glyph miss callback ---

void SdCardFont::applyGlyphMissCallback(uint8_t styleIdx) {
  overflowCtx_[styleIdx].self = this;
  overflowCtx_[styleIdx].styleIdx = styleIdx;

  auto& s = styleData(styleIdx);
  s.stubData.glyphMissHandler = &SdCardFont::onGlyphMiss;
  s.stubData.glyphMissCtx = &overflowCtx_[styleIdx];
  s.stubData.coverageHandler = &SdCardFont::onCoverageQuery;
  s.stubData.shapeHandler = s.shaper ? &SdCardFont::onShape : nullptr;
}

bool SdCardFont::onCoverageQuery(void* ctx, const uint32_t codepoint) {
  const auto* octx = static_cast<OverflowContext*>(ctx);
  if (!octx->self->hasStyle(octx->styleIdx)) return false;
  const PerStyle& s = octx->self->styleData(octx->styleIdx);
  if (!s.hasCoverageIndex()) return false;  // coverage index freed/never loaded
  return octx->self->findGlobalGlyphIndex(s, codepoint) >= 0;
}

// --- Shaping section ---

namespace {
constexpr char SHAPING_MAGIC[4] = {'C', 'P', 'S', 'H'};
constexpr uint16_t SHAPING_VERSION = 2;  // 2: the layout font carries its shaping plans (CPpl)
// magic(4) version(2) reserved(2) ppem26_6(4) blobLength(4) blobHash(4)
constexpr uint32_t SHAPING_HEADER_SIZE = 20;
// An Indic layout font is 5-80 KB; anything far larger is not one.
constexpr uint32_t SHAPING_MAX_BLOB = 256 * 1024;
}  // namespace

bool SdCardFont::loadShapingSection(HalFile& file, const uint8_t styleIdx, const uint32_t sectionOffset) {
  uint8_t header[SHAPING_HEADER_SIZE];
  if (!file.seekSet(sectionOffset) || file.read(header, sizeof(header)) != static_cast<int>(sizeof(header))) {
    LOG_ERR("SDCF", "Style %u: unreadable shaping section at %u", styleIdx, sectionOffset);
    return false;
  }
  const uint16_t version = readU16(header + 4);
  const uint32_t ppem26_6 = readU32(header + 8);
  const uint32_t length = readU32(header + 12);
  // FNV-1a of the blob: every size of a family carries the same layout font,
  // and the shapers share one copy of it through this key.
  const uint32_t contentHash = readU32(header + 16);
  if (memcmp(header, SHAPING_MAGIC, sizeof(SHAPING_MAGIC)) != 0 || version != SHAPING_VERSION || ppem26_6 == 0 ||
      length == 0 || length > SHAPING_MAX_BLOB) {
    LOG_ERR("SDCF", "Style %u: unsupported shaping section (v%u, %u bytes)", styleIdx, version, length);
    return false;
  }
  // The blob's last byte must be in the file: a copy cut short would otherwise
  // fail every load of it.
  uint8_t last;
  if (!file.seekSet(sectionOffset + SHAPING_HEADER_SIZE + length - 1) || file.read(&last, 1) != 1) {
    LOG_ERR("SDCF", "Style %u: shaping section truncated (%u-byte blob)", styleIdx, length);
    return false;
  }
  auto& s = styleData(styleIdx);
  s.shaper = new (std::nothrow) ComplexShaper();
  if (!s.shaper) {
    LOG_ERR("SDCF", "Style %u: OOM creating shaper", styleIdx);
    return false;
  }
  s.shapingBlobOffset = sectionOffset + SHAPING_HEADER_SIZE;
  s.shapingBlobLength = length;
  s.shapingBlobKey = contentHash | 1u;
  s.shaper->setBlobSource(&SdCardFont::loadShapingBlob, &overflowCtx_[styleIdx], s.shapingBlobKey);
  s.shaper->setScale(ppem26_6);
  return true;
}

namespace {
struct BlobFileCtx {
  HalFile* file;
  uint32_t base;
};

bool readBlobChunk(void* ctx, const uint32_t offset, uint8_t* buf, const uint32_t length) {
  const auto* c = static_cast<BlobFileCtx*>(ctx);
  return c->file->seekSet(c->base + offset) && c->file->read(buf, length) == static_cast<int>(length);
}
}  // namespace

bool SdCardFont::loadShapingBlob(void* ctx, ComplexShaper::Blob* out) {
  const auto* octx = static_cast<OverflowContext*>(ctx);
  const PerStyle& s = octx->self->styleData(octx->styleIdx);
  HalFile file;
  if (!Storage.openFileForRead("SDCF", octx->self->filePath_, file)) {
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  BlobFileCtx source{&file, s.shapingBlobOffset};

  // No-PSRAM boards map the layout font from internal flash (see
  // FlashBlobCache.h); otherwise it is read into the heap, within the limit
  // ComplexShaper sets.
  if (const uint8_t* mapped = FlashBlobCache::acquire(s.shapingBlobKey, s.shapingBlobLength, readBlobChunk, &source)) {
    *out = ComplexShaper::Blob{mapped, s.shapingBlobLength, &FlashBlobCache::release};
    return true;
  }
  // A layout font the heap may not hold shapes only when mapped from flash.
  if (s.shapingBlobLength > ComplexShaper::memoryStats().maxHeapSource) {
    if (FlashBlobCache::canHold(s.shapingBlobKey, s.shapingBlobLength)) {
      ComplexShaper::noteSourceUnavailable();  // the flash copy may succeed later
    } else {
      LOG_ERR("SDCF", "%u-byte shaping data fits neither the heap nor a flash cache here; text is not shaped",
              s.shapingBlobLength);
    }
    return false;
  }
  auto* blob = static_cast<uint8_t*>(ComplexShaper::allocate(s.shapingBlobLength));
  if (!blob) return false;
  if (!readBlobChunk(&source, 0, blob, s.shapingBlobLength)) {
    LOG_ERR("SDCF", "Failed to read %u-byte shaping blob", s.shapingBlobLength);
    ComplexShaper::deallocate(blob);
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  *out = ComplexShaper::Blob{blob, s.shapingBlobLength, nullptr};
  return true;
}

bool SdCardFont::onShape(void* ctx, const char* utf8, std::string* out) {
  const auto* octx = static_cast<OverflowContext*>(ctx);
  ComplexShaper* shaper = octx->self->styleData(octx->styleIdx).shaper;
  return shaper != nullptr && shaper->shape(utf8, *out);
}

// --- Compute per-style file offsets from a base data offset ---

void SdCardFont::computeStyleFileOffsets(PerStyle& s, uint32_t baseOffset) {
  s.intervalsFileOffset = baseOffset;
  s.glyphsFileOffset = s.intervalsFileOffset + s.header.intervalCount * sizeof(EpdUnicodeInterval);
  s.kernLeftFileOffset = s.glyphsFileOffset + s.header.glyphCount * sizeof(EpdGlyph);
  s.kernRightFileOffset = s.kernLeftFileOffset + s.header.kernLeftEntryCount * sizeof(EpdKernClassEntry);
  s.kernMatrixFileOffset = s.kernRightFileOffset + s.header.kernRightEntryCount * sizeof(EpdKernClassEntry);
  s.ligatureFileOffset =
      s.kernMatrixFileOffset + static_cast<uint32_t>(s.header.kernLeftClassCount) * s.header.kernRightClassCount;
  s.bitmapFileOffset = s.ligatureFileOffset + s.header.ligaturePairCount * sizeof(EpdLigaturePair);
}

// --- Load ---

bool SdCardFont::readFileHeader(HalFile& file, bool& is2Bit, uint32_t& hash) {
  uint8_t headerBuf[HEADER_SIZE];
  if (file.read(headerBuf, HEADER_SIZE) != HEADER_SIZE) {
    LOG_ERR("SDCF", "Failed to read header");
    return false;
  }

  if (memcmp(headerBuf, CPFONT_MAGIC, 8) != 0) {
    LOG_ERR("SDCF", "Invalid magic bytes");
    return false;
  }

  uint16_t fileVersion = readU16(headerBuf + 8);
  if (fileVersion != CPFONT_VERSION) {
    LOG_ERR("SDCF", "Unsupported version: %u (expected %u)", fileVersion, CPFONT_VERSION);
    return false;
  }

  // Begin content hash: accumulate global header
  hash = fnv1a(headerBuf, HEADER_SIZE);

  is2Bit = (readU16(headerBuf + 10) & 1) != 0;

  uint8_t styleCount = headerBuf[12];
  if (styleCount == 0 || styleCount > MAX_STYLES) {
    LOG_ERR("SDCF", "Invalid style count: %u", styleCount);
    return false;
  }
  styles_ = makeUniqueNoThrow<PerStyle[]>(styleCount);
  if (!styles_) {
    LOG_ERR("SDCF", "OOM: %u style records", styleCount);
    return false;
  }
  // Set before the TOC loop so a failure part-way frees every record allocated here.
  styleCount_ = styleCount;
  return true;
}

bool SdCardFont::readStyleTocEntry(HalFile& file, const uint8_t tocIndex, const bool is2Bit, uint32_t& hash,
                                   uint32_t* shapingOffsets) {
  uint8_t tocBuf[STYLE_TOC_ENTRY_SIZE];
  if (file.read(tocBuf, STYLE_TOC_ENTRY_SIZE) != STYLE_TOC_ENTRY_SIZE) {
    LOG_ERR("SDCF", "Failed to read style TOC entry %u", tocIndex);
    freeAll();
    return false;
  }

  // Accumulate TOC entry into content hash
  hash = fnv1a(tocBuf, STYLE_TOC_ENTRY_SIZE, hash);

  uint8_t styleId = tocBuf[0];
  if (styleId >= MAX_STYLES) {
    LOG_ERR("SDCF", "Invalid styleId %u in TOC", styleId);
    file.close();
    freeAll();
    return false;
  }

  if (hasStyle(styleId)) {
    // A repeated id would leave one record unreachable and its style silently replaced.
    LOG_ERR("SDCF", "Duplicate styleId %u in TOC", styleId);
    file.close();
    freeAll();
    return false;
  }
  styleSlots_[styleId] = static_cast<uint8_t>(tocIndex + 1);
  auto& s = styleData(styleId);
  s.header.intervalCount = readU32(tocBuf + 4);
  s.header.glyphCount = readU32(tocBuf + 8);
  s.header.advanceY = tocBuf[12];
  s.header.ascender = readI16(tocBuf + 13);
  s.header.descender = readI16(tocBuf + 15);
  s.header.kernLeftEntryCount = readU16(tocBuf + 17);
  s.header.kernRightEntryCount = readU16(tocBuf + 19);
  s.header.kernLeftClassCount = tocBuf[21];
  s.header.kernRightClassCount = tocBuf[22];
  s.header.ligaturePairCount = tocBuf[23];
  s.header.is2Bit = is2Bit;

  // Sanity-check counts to reject malformed files before allocating.
  // Kern class counts are uint8 (bounded by type). Entry counts are uint16
  // but in practice a sane font has far fewer than 4096 per-side kern entries.
  // CJK fonts can have many sparse intervals (one per contiguous glyph run),
  // so MAX_INTERVALS is set to 16384 to accommodate full CJK coverage.
  static constexpr uint32_t MAX_INTERVALS = 16384;
  static constexpr uint32_t MAX_GLYPHS = 65536;
  static constexpr uint32_t MAX_KERN_ENTRIES = 4096;
  if (s.header.intervalCount > MAX_INTERVALS || s.header.glyphCount > MAX_GLYPHS ||
      s.header.kernLeftEntryCount > MAX_KERN_ENTRIES || s.header.kernRightEntryCount > MAX_KERN_ENTRIES) {
    LOG_ERR("SDCF", "Style %u: unreasonable counts (iv=%u, gl=%u, kL=%u, kR=%u)", styleId, s.header.intervalCount,
            s.header.glyphCount, s.header.kernLeftEntryCount, s.header.kernRightEntryCount);
    file.close();
    freeAll();
    return false;
  }

  uint32_t dataOffset = readU32(tocBuf + 24);
  computeStyleFileOffsets(s, dataOffset);
  // Formerly reserved: files without shaping data carry zero here.
  shapingOffsets[styleId] = readU32(tocBuf + 28);
  return true;
}

bool SdCardFont::validateIntervals(HalFile& file, PerStyle& s, const uint8_t styleIdx, IntervalScan& scan) {
  // Later code (findGlobalGlyphIndex, glyph reads) trusts these records. A malformed file
  // could otherwise drive out-of-range glyph indices into bogus on-disk reads.
  uint32_t expectedOffset = 0;
  uint32_t prevLast = 0;
  EpdUnicodeInterval iv{};
  PerStyle::PackCursor shareCursors[MAX_SHARED_INTERVALS] = {};
  for (uint32_t j = 0; j < s.header.intervalCount; ++j) {
    if (file.read(reinterpret_cast<uint8_t*>(&iv), sizeof(iv)) != sizeof(iv)) {
      LOG_ERR("SDCF", "Failed to read interval %u for style %u", j, styleIdx);
      freeAll();
      return false;
    }
    if (iv.first > iv.last) {
      LOG_ERR("SDCF", "Style %u: invalid interval %u (first 0x%lX > last 0x%lX)", styleIdx, j,
              static_cast<unsigned long>(iv.first), static_cast<unsigned long>(iv.last));
      file.close();
      freeAll();
      return false;
    }
    const uint32_t span = iv.last - iv.first + 1;
    const bool overlapsPrev = (j > 0 && iv.first <= prevLast);
    const bool spanTooBig = (span > s.header.glyphCount);
    const bool offsetMismatch = (iv.offset != expectedOffset);
    const bool offsetOverruns = (iv.offset > s.header.glyphCount - span);
    if (overlapsPrev || spanTooBig || offsetMismatch || offsetOverruns) {
      LOG_ERR("SDCF", "Style %u: invalid interval layout at %u (overlap=%d span=%u offMis=%d offOver=%d)", styleIdx, j,
              overlapsPrev, span, offsetMismatch, offsetOverruns);
      file.close();
      freeAll();
      return false;
    }
    // Intervals are sorted, so the first one reaching past the BMP starts the tail that
    // stays on the card (see PerStyle::tailIntervalCount).
    if (iv.first > UINT16_MAX) {
      if (s.tailIntervalCount == 0) s.residentIntervalCount = j;
      s.tailIntervalCount++;
    } else {
      if (iv.last > UINT16_MAX || iv.offset > UINT16_MAX) scan.canUseBmp16 = false;
      scan.packedBytes += varintSize(iv.first - (j == 0 ? 0 : prevLast + 1)) + varintSize(span - 1);
    }
    // Only the resident runs are shared; each font keeps its own above-BMP tail on the card.
    for (size_t k = 0; iv.first <= UINT16_MAX && k < MAX_SHARED_INTERVALS && scan.shareCandidates != 0; k++) {
      if ((scan.shareCandidates & (1u << k)) == 0) continue;
      EpdUnicodeInterval rec{};
      const bool same = residentRecord(viewOf(&sharedIntervals[k]), j, shareCursors[k], rec) && rec.first == iv.first &&
                        rec.last == iv.last && rec.offset == iv.offset;
      if (!same) scan.shareCandidates &= static_cast<uint16_t>(~(1u << k));
    }
    expectedOffset += span;
    prevLast = iv.last;
  }
  if (s.tailIntervalCount == 0) s.residentIntervalCount = s.header.intervalCount;
  s.tailIntervalFileOffset =
      s.intervalsFileOffset + s.residentIntervalCount * static_cast<uint32_t>(sizeof(EpdUnicodeInterval));
  return true;
}

bool SdCardFont::shareIntervals(PerStyle& s, const uint8_t styleIdx, const IntervalScan& scan, const bool usePacked) {
  for (size_t k = 0; k < MAX_SHARED_INTERVALS && scan.shareCandidates != 0; k++) {
    if ((scan.shareCandidates & (1u << k)) == 0) continue;
    auto& entry = sharedIntervals[k];
    // Identical runs can still be held in another resident form when the two fonts disagree on
    // glyph count; aliasing across forms would misread the table.
    const bool entryPacked = entry.packed != nullptr;
    const bool entryBmp16 = !entryPacked && entry.bmp != nullptr;
    if (entry.residentCount != s.residentIntervalCount || entryPacked != usePacked ||
        (!usePacked && entryBmp16 != scan.canUseBmp16)) {
      continue;
    }
    // The tables are never written after loading, hence the const_casts.
    s.fullIntervals = static_cast<EpdUnicodeInterval*>(const_cast<void*>(entry.full));
    s.bmpIntervals = static_cast<PerStyle::BmpInterval16*>(const_cast<void*>(entry.bmp));
    s.packedIntervals = static_cast<uint8_t*>(const_cast<void*>(entry.packed));
    s.packBlocks = static_cast<PerStyle::PackBlock*>(const_cast<void*>(entry.blocks));
    s.packBlockCount = entry.packBlockCount;
    s.packedBytes = entry.packedBytes;
    s.intervalsArePacked = entryPacked;
    s.intervalsAreBmp16 = entryBmp16;
    entry.refs++;
    LOG_DBG(
        "SDCF", "Style %u: sharing a loaded %u-interval table (%u B not allocated)", styleIdx, s.residentIntervalCount,
        entryPacked ? s.packedBytes + s.packBlockCount * static_cast<uint32_t>(sizeof(PerStyle::PackBlock))
                    : s.residentIntervalCount * (entryBmp16 ? 6u : static_cast<uint32_t>(sizeof(EpdUnicodeInterval))));
    return true;
  }
  return false;
}

bool SdCardFont::readPackedIntervals(HalFile& file, PerStyle& s, const uint8_t styleIdx, const uint32_t packedBytes,
                                     const uint32_t packBlockCount) {
  EpdUnicodeInterval iv{};
  s.packedIntervals = new (std::nothrow) uint8_t[packedBytes];
  s.packBlocks = new (std::nothrow) PerStyle::PackBlock[packBlockCount];
  if (!s.packedIntervals || !s.packBlocks) {
    LOG_ERR("SDCF", "Failed to allocate packed intervals for style %u: %u + %u B (free=%u largest=%u)", styleIdx,
            packedBytes, static_cast<unsigned>(packBlockCount * sizeof(PerStyle::PackBlock)),
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    freeAll();
    return false;
  }
  uint8_t* w = s.packedIntervals;
  uint32_t nextCp = 0;
  uint32_t glyph = 0;
  for (uint32_t j = 0; j < s.residentIntervalCount; ++j) {
    if (file.read(reinterpret_cast<uint8_t*>(&iv), sizeof(iv)) != sizeof(iv)) {
      LOG_ERR("SDCF", "Failed to read packed interval %u for style %u", j, styleIdx);
      freeAll();
      return false;
    }
    const uint32_t span = iv.last - iv.first + 1;
    if (j % PerStyle::PACK_BLOCK == 0) {
      s.packBlocks[j / PerStyle::PACK_BLOCK] = {static_cast<uint16_t>(iv.first), static_cast<uint16_t>(glyph),
                                                static_cast<uint16_t>(w - s.packedIntervals)};
    }
    // The validation pass sized the buffer from these same records; stop rather than overrun
    // if the file changed under us.
    if (iv.first < nextCp || iv.last < iv.first || iv.last > UINT16_MAX ||
        static_cast<uint32_t>(w - s.packedIntervals) + varintSize(iv.first - nextCp) + varintSize(span - 1) >
            packedBytes) {
      LOG_ERR("SDCF", "Style %u: packed intervals overran %u B", styleIdx, packedBytes);
      freeAll();
      return false;
    }
    w = writeVarint(w, iv.first - nextCp);
    w = writeVarint(w, span - 1);
    nextCp = iv.last + 1;
    glyph += span;
  }
  s.packBlockCount = packBlockCount;
  s.packedBytes = packedBytes;
  s.intervalsArePacked = true;
  return true;
}

bool SdCardFont::readBmpIntervals(HalFile& file, PerStyle& s, const uint8_t styleIdx) {
  EpdUnicodeInterval iv{};
  s.bmpIntervals = new (std::nothrow) PerStyle::BmpInterval16[s.residentIntervalCount];
  if (!s.bmpIntervals) {
    // Size AND heap state: a failure here says nothing on its own -- the table is a few
    // hundred bytes for a typical CJK font, so the interesting number is what the heap
    // could still hand out when even that did not fit.
    LOG_ERR("SDCF", "Failed to allocate compact intervals for style %u: %u x 6 = %u B (free=%u largest=%u)", styleIdx,
            s.residentIntervalCount, s.residentIntervalCount * 6u,
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    freeAll();
    return false;
  }
  for (uint32_t j = 0; j < s.residentIntervalCount; ++j) {
    if (file.read(reinterpret_cast<uint8_t*>(&iv), sizeof(iv)) != sizeof(iv)) {
      LOG_ERR("SDCF", "Failed to read compact interval %u for style %u", j, styleIdx);
      freeAll();
      return false;
    }
    s.bmpIntervals[j] = {static_cast<uint16_t>(iv.first), static_cast<uint16_t>(iv.last),
                         static_cast<uint16_t>(iv.offset)};
  }
  s.intervalsAreBmp16 = true;
  return true;
}

bool SdCardFont::readFullIntervals(HalFile& file, PerStyle& s, const uint8_t styleIdx) {
  s.fullIntervals = psramNewArray<EpdUnicodeInterval>(s.residentIntervalCount);
  if (!s.fullIntervals) {
    LOG_ERR("SDCF", "Failed to allocate %u intervals for style %u: %u B (free=%u largest=%u)", s.residentIntervalCount,
            styleIdx, static_cast<unsigned>(s.residentIntervalCount * sizeof(EpdUnicodeInterval)),
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    freeAll();
    return false;
  }
  size_t intervalsBytes = s.residentIntervalCount * sizeof(EpdUnicodeInterval);
  if (file.read(reinterpret_cast<uint8_t*>(s.fullIntervals), intervalsBytes) != static_cast<int>(intervalsBytes)) {
    LOG_ERR("SDCF", "Failed to read intervals for style %u", styleIdx);
    freeAll();
    return false;
  }
  return true;
}

void SdCardFont::registerIntervals(const PerStyle& s) {
  // Offer the complete table to later loads. With the registry full it stays private.
  RegistryLock lock;
  for (auto& entry : sharedIntervals) {
    if (entry.key()) continue;
    entry.full = s.fullIntervals;
    entry.bmp = s.bmpIntervals;
    entry.packed = s.packedIntervals;
    entry.blocks = s.packBlocks;
    entry.residentCount = s.residentIntervalCount;
    entry.packBlockCount = s.packBlockCount;
    entry.packedBytes = s.packedBytes;
    entry.refs = 1;
    break;
  }
}

bool SdCardFont::loadStyleIntervals(HalFile& file, const uint8_t styleIdx) {
  auto& s = styleData(styleIdx);

  if (!file.seekSet(s.intervalsFileOffset)) {
    LOG_ERR("SDCF", "Failed to seek to intervals for style %u", styleIdx);
    freeAll();
    return false;
  }

  IntervalScan scan;
  scan.canUseBmp16 = s.header.glyphCount <= UINT16_MAX;

  // A loaded table with this exact content -- another style of this file, or another size of
  // this family -- is shared instead of copied (see SharedIntervals). That saves the PEAK too:
  // allocating first and de-duplicating afterwards would still need both tables at once, which
  // is what fails on a tight heap. The comparison rides along with the validation read below,
  // so it costs no second pass and no buffer. A table stays a candidate only while it has
  // matched every resident record so far. The lock keeps the candidates alive until the
  // decision; a font whose above-BMP tail differs can still share its resident runs.
  RegistryLock registryLock;
  for (size_t k = 0; k < MAX_SHARED_INTERVALS; k++) {
    if (sharedIntervals[k].key()) scan.shareCandidates |= static_cast<uint16_t>(1u << k);
  }
  if (!validateIntervals(file, s, styleIdx, scan)) return false;
  const uint32_t packBlockCount = (s.residentIntervalCount + PerStyle::PACK_BLOCK - 1) / PerStyle::PACK_BLOCK;
  const bool usePacked = scan.canUseBmp16 && s.residentIntervalCount > PerStyle::PACK_BLOCK * 4 &&
                         scan.packedBytes <= UINT16_MAX &&
                         scan.packedBytes + packBlockCount * sizeof(PerStyle::PackBlock) < s.residentIntervalCount * 6u;

  // Survived every resident record: share that table instead of allocating a copy.
  const bool shared = shareIntervals(s, styleIdx, scan, usePacked);

  // A shared table holds a reference now; a private one is registered once it is complete.
  registryLock.unlock();

  // Only the allocate-and-read path needs the records again; a shared style is done.
  if (!shared) {
    if (!file.seekSet(s.intervalsFileOffset)) {
      LOG_ERR("SDCF", "Failed to seek back to intervals for style %u", styleIdx);
      freeAll();
      return false;
    }
    const bool complete = usePacked          ? readPackedIntervals(file, s, styleIdx, scan.packedBytes, packBlockCount)
                          : scan.canUseBmp16 ? readBmpIntervals(file, s, styleIdx)
                                             : readFullIntervals(file, s, styleIdx);
    if (!complete) return false;
    registerIntervals(s);
  }
  if (s.tailIntervalCount > 0 || s.intervalsArePacked) {
    const uint32_t residentBytes =
        s.intervalsArePacked
            ? s.packedBytes + s.packBlockCount * static_cast<uint32_t>(sizeof(PerStyle::PackBlock))
            : s.residentIntervalCount * (s.intervalsAreBmp16 ? 6u : static_cast<uint32_t>(sizeof(EpdUnicodeInterval)));
    LOG_DBG("SDCF", "Style %u: %u resident intervals (%u bytes%s), %u above-BMP intervals stay on card", styleIdx,
            s.residentIntervalCount, residentBytes, s.intervalsArePacked ? ", packed" : "", s.tailIntervalCount);
  }
  return true;
}

void SdCardFont::initLoadedStyle(HalFile& file, const uint8_t styleIdx, const uint32_t shapingOffset) {
  auto& s = styleData(styleIdx);
  memset(&s.stubData, 0, sizeof(s.stubData));
  s.stubData.advanceY = s.header.advanceY;
  s.stubData.ascender = s.header.ascender;
  s.stubData.descender = s.header.descender;
  s.stubData.is2Bit = s.header.is2Bit;

  s.epdFont.data = &s.stubData;
  // A bad shaping section only costs complex-script shaping, not the font.
  // Page caches store the layout font's glyph IDs, so its hash joins the font's.
  if (shapingOffset != 0 && loadShapingSection(file, styleIdx, shapingOffset)) {
    contentHash_ = fnv1a(reinterpret_cast<const uint8_t*>(&s.shapingBlobKey), sizeof(s.shapingBlobKey), contentHash_);
  }
  applyGlyphMissCallback(styleIdx);
}

void SdCardFont::logLoadedStyles(const char* path) const {
  LOG_DBG("SDCF", "Loaded: %s (v%u, %u styles)", path, CPFONT_VERSION, styleCount_);
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    if (!hasStyle(i)) continue;
    const auto& h = styleData(i).header;
    LOG_DBG("SDCF", "  style[%u]: %u intervals, %u glyphs, advY=%u, asc=%d, desc=%d, kernL=%u, kernR=%u, ligs=%u", i,
            h.intervalCount, h.glyphCount, h.advanceY, h.ascender, h.descender, h.kernLeftEntryCount,
            h.kernRightEntryCount, h.ligaturePairCount);
  }
}

bool SdCardFont::load(const char* path) {
  freeAll();
  if (strlen(path) >= sizeof(filePath_)) {
    LOG_ERR("SDCF", "Path too long (%zu bytes, max %zu)", strlen(path), sizeof(filePath_) - 1);
    return false;
  }
  strncpy(filePath_, path, sizeof(filePath_) - 1);
  filePath_[sizeof(filePath_) - 1] = '\0';

  HalFile file;
  if (!Storage.openFileForRead("SDCF", path, file)) {
    LOG_ERR("SDCF", "Failed to open .cpfont: %s", path);
    return false;
  }
  fileSize_ = static_cast<uint32_t>(file.fileSize());
  corruptGlyphsLogged_ = 0;

  // A failed step frees what load() allocated so far; no style may be used after it.
  bool is2Bit = false;
  uint32_t hash = 0;
  if (!readFileHeader(file, is2Bit, hash)) return false;

  uint32_t shapingOffsets[MAX_STYLES] = {};
  for (uint8_t i = 0; i < styleCount_; i++) {
    if (!readStyleTocEntry(file, i, is2Bit, hash, shapingOffsets)) return false;
  }

  contentHash_ = hash;

  // Load full intervals into RAM for each present style. BMP-only fonts with
  // fewer than 65536 glyphs use a compact 6-byte interval table instead of the
  // on-disk 12-byte table; large sparse CJK subsets otherwise keep tens of KB
  // of always-resident heap just for lookup metadata.
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    if (!hasStyle(i)) continue;
    if (!loadStyleIntervals(file, i)) return false;
    initLoadedStyle(file, i, shapingOffsets[i]);
  }

  loaded_ = true;

  logLoadedStyles(path);
  return true;
}

// --- Codepoint lookup ---

bool SdCardFont::coversCodepoint(const uint32_t cp, const uint8_t styleId) const {
  if (styleId >= MAX_STYLES || !hasStyle(styleId)) return false;
  return findGlobalGlyphIndex(styleData(styleId), cp) >= 0;
}

int32_t SdCardFont::findGlobalGlyphIndex(const PerStyle& s, uint32_t codepoint) const {
  // Above the BMP the interval table is not resident (see PerStyle::tailIntervalCount):
  // binary-search that short tail straight from the card.
  if (codepoint > UINT16_MAX) {
    if (s.tailIntervalCount == 0) return -1;
    HalFile file;
    if (!Storage.openFileForRead("SDCF", filePath_, file)) return -1;
    int left = 0;
    int right = static_cast<int>(s.tailIntervalCount) - 1;
    while (left <= right) {
      const int mid = left + (right - left) / 2;
      EpdUnicodeInterval iv{};
      if (!file.seekSet(s.tailIntervalFileOffset + static_cast<uint32_t>(mid) * sizeof(iv)) ||
          file.read(reinterpret_cast<uint8_t*>(&iv), sizeof(iv)) != sizeof(iv)) {
        return -1;
      }
      if (codepoint < iv.first) {
        right = mid - 1;
      } else if (codepoint > iv.last) {
        left = mid + 1;
      } else {
        return static_cast<int32_t>(iv.offset + (codepoint - iv.first));
      }
    }
    return -1;
  }

  if (s.intervalsArePacked) return findPackedGlyphIndex(s, codepoint);

  int left = 0;
  int right = static_cast<int>(s.residentIntervalCount) - 1;
  while (left <= right) {
    int mid = left + (right - left) / 2;
    const uint32_t first = s.intervalsAreBmp16 ? s.bmpIntervals[mid].first : s.fullIntervals[mid].first;
    const uint32_t last = s.intervalsAreBmp16 ? s.bmpIntervals[mid].last : s.fullIntervals[mid].last;
    if (codepoint < first) {
      right = mid - 1;
    } else if (codepoint > last) {
      left = mid + 1;
    } else {
      const uint32_t offset = s.intervalsAreBmp16 ? s.bmpIntervals[mid].offset : s.fullIntervals[mid].offset;
      return static_cast<int32_t>(offset + (codepoint - first));
    }
  }
  return -1;
}

int32_t SdCardFont::findPackedGlyphIndex(const PerStyle& s, const uint32_t codepoint) {
  // The last block starting at or before the codepoint.
  int left = 0;
  int right = static_cast<int>(s.packBlockCount) - 1;
  int block = -1;
  while (left <= right) {
    const int mid = left + (right - left) / 2;
    if (s.packBlocks[mid].firstCp <= codepoint) {
      block = mid;
      left = mid + 1;
    } else {
      right = mid - 1;
    }
  }
  if (block < 0) return -1;
  const PerStyle::PackBlock& b = s.packBlocks[block];
  const uint8_t* p = s.packedIntervals + b.byteOffset;
  const uint32_t runs = std::min<uint32_t>(
      PerStyle::PACK_BLOCK, s.residentIntervalCount - static_cast<uint32_t>(block) * PerStyle::PACK_BLOCK);
  uint32_t first = b.firstCp;
  uint32_t glyph = b.glyphIndex;
  for (uint32_t r = 0; r < runs; ++r) {
    const uint32_t gap = readVarint(p);
    const uint32_t len = readVarint(p) + 1;
    if (r > 0) first += gap;
    if (codepoint < first) return -1;
    if (codepoint < first + len) return static_cast<int32_t>(glyph + (codepoint - first));
    glyph += len;
    first += len;
  }
  return -1;
}

SdCardFont::IntervalView SdCardFont::viewOf(const void* entry) {
  const auto& e = *static_cast<const SharedIntervals*>(entry);
  IntervalView v;
  v.full = static_cast<const EpdUnicodeInterval*>(e.full);
  v.bmp = static_cast<const PerStyle::BmpInterval16*>(e.bmp);
  v.packed = static_cast<const uint8_t*>(e.packed);
  v.residentCount = e.residentCount;
  return v;
}

bool SdCardFont::residentRecord(const IntervalView& o, const uint32_t j, PerStyle::PackCursor& cursor,
                                EpdUnicodeInterval& out) {
  if (j >= o.residentCount) return false;
  if (o.packed) {
    const uint8_t* p = o.packed + cursor.byte;
    const uint32_t gap = readVarint(p);
    const uint32_t len = readVarint(p) + 1;
    cursor.byte = static_cast<uint32_t>(p - o.packed);
    out.first = cursor.nextCp + gap;
    out.last = out.first + len - 1;
    out.offset = cursor.glyph;
    cursor.nextCp = out.last + 1;
    cursor.glyph += len;
    return true;
  }
  if (o.bmp) {
    out.first = o.bmp[j].first;
    out.last = o.bmp[j].last;
    out.offset = o.bmp[j].offset;
    return true;
  }
  out = o.full[j];
  return true;
}

bool SdCardFont::glyphEntryValid(const PerStyle& s, const EpdGlyph& glyph, const uint32_t codepoint) {
  const uint32_t pixels = static_cast<uint32_t>(glyph.width) * glyph.height;
  const uint32_t packed = s.header.is2Bit ? (pixels + 3) / 4 : (pixels + 7) / 8;
  const uint64_t end = static_cast<uint64_t>(s.bitmapFileOffset) + glyph.dataOffset + glyph.dataLength;
  if (glyph.dataLength == packed && end <= fileSize_) return true;
  if (corruptGlyphsLogged_ == 0) corruptGlyphNotice_ = true;
  if (corruptGlyphsLogged_ < 3) {
    corruptGlyphsLogged_++;
    LOG_ERR("SDCF", "Corrupt glyph for U+%04X in %s (%ux%u, %u bytes at %u); drawing it as missing",
            static_cast<unsigned>(codepoint), filePath_, glyph.width, glyph.height, glyph.dataLength,
            static_cast<unsigned>(glyph.dataOffset));
  }
  return false;
}

EpdGlyph SdCardFont::blankGlyph(const uint8_t styleIdx) const {
  EpdGlyph glyph = {};
  glyph.advanceX = fullWidthAdvance_[styleIdx];
  return glyph;
}

// --- Prewarm ---

namespace {
const char* singleTextGetter(const void* ctx, uint32_t) { return static_cast<const char*>(ctx); }
}  // namespace

int SdCardFont::prewarm(const char* utf8Text, uint8_t styleMask, bool metadataOnly, bool loadKernLig, bool accumulate) {
  return prewarm(&singleTextGetter, utf8Text, 1, styleMask, metadataOnly, loadKernLig, accumulate);
}

uint32_t SdCardFont::prewarmCodepointBudget(const uint8_t styleMask) const {
  // Cap the unique-codepoint budget by what the heap can actually hold as a
  // full mini arena (glyph structs + bitmaps, working headroom left over).
  // Multi-string batches only: a several-hundred-chapter CJK table of
  // contents would otherwise extract up to MAX_PAGE_GLYPHS and fail the whole
  // arena allocation — better to load the first screens' worth and let
  // scrolling union-in the rest page by page. Per-string requests are small
  // and already bounded by the union gate in prewarmStyle (running the check
  // there would also log per draw call); metadata-only prewarms load no
  // bitmaps. Bytes/glyph prefers the measured average from the resident mini:
  // Hangul ink boxes run well under the advanceY-squared em estimate, which
  // otherwise roughly halves the usable budget.
  uint32_t cpBudget = MAX_PAGE_GLYPHS;
  uint8_t refStyle = MAX_STYLES;
  for (uint8_t si = 0; si < MAX_STYLES && refStyle == MAX_STYLES; si++) {
    if ((styleMask & (1 << si)) && hasStyle(si)) refStyle = si;
  }
  if (refStyle < MAX_STYLES) {
    const auto& s = styleData(refStyle);
    const uint32_t bpp = s.header.is2Bit ? 2 : 1;
    uint32_t bitmapPerGlyph = (static_cast<uint32_t>(s.header.advanceY) * s.header.advanceY * bpp) / 8 + 4;
    if (s.miniGlyphCount > 0 && s.miniBitmapUsed > 0) {
      bitmapPerGlyph = s.miniBitmapUsed / s.miniGlyphCount;
    }
    const uint32_t perGlyph = bitmapPerGlyph + sizeof(EpdGlyph);
    constexpr uint32_t PREWARM_HEAP_HEADROOM = 16 * 1024;
    const uint32_t freeHeap = ESP.getFreeHeap();
    const uint32_t budgetBytes = freeHeap > PREWARM_HEAP_HEADROOM ? freeHeap - PREWARM_HEAP_HEADROOM : 0;
    const uint32_t budgetGlyphs = budgetBytes / (perGlyph > 0 ? perGlyph : 1);
    if (budgetGlyphs < cpBudget) {
      cpBudget = budgetGlyphs;
    }
  }
  return cpBudget;
}

uint32_t SdCardFont::collectPrewarmCodepoints(TextGetter getter, const void* ctx, const uint32_t textCount,
                                              const uint32_t cpBudget, uint32_t* codepoints) {
  uint32_t cpCount = 0;
  for (uint32_t ti = 0; ti < textCount && cpCount < cpBudget; ti++) {
    const char* text = getter(ctx, ti);
    if (text == nullptr) continue;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
    while (*p && cpCount < cpBudget) {
      uint32_t cp = utf8NextCodepoint(&p);
      if (cp == 0) break;
      if (shaping::isPositionToken(cp)) continue;  // modifies the next glyph; has no glyph of its own

      bool found = false;
      for (uint32_t i = 0; i < cpCount; i++) {
        if (codepoints[i] == cp) {
          found = true;
          break;
        }
      }
      if (!found) {
        codepoints[cpCount++] = cp;
      }
    }
  }

  // Always include the replacement character
  {
    bool hasReplacement = false;
    for (uint32_t i = 0; i < cpCount; i++) {
      if (codepoints[i] == REPLACEMENT_GLYPH) {
        hasReplacement = true;
        break;
      }
    }
    if (!hasReplacement && cpCount < MAX_PAGE_GLYPHS) {
      codepoints[cpCount++] = REPLACEMENT_GLYPH;
    }
  }
  return cpCount;
}

void SdCardFont::addLigatureOutputs(const uint8_t styleMask, uint32_t* codepoints, uint32_t& cpCount) {
  for (uint8_t si = 0; si < MAX_STYLES; si++) {
    if (!(styleMask & (1 << si)) || !hasStyle(si)) continue;
    auto& s = styleData(si);

    loadStyleKernLigatureData(s);
    if (s.ligaturePairs && s.header.ligaturePairCount > 0) {
      for (uint8_t li = 0; li < s.header.ligaturePairCount && cpCount < MAX_PAGE_GLYPHS; li++) {
        uint32_t leftCp = s.ligaturePairs[li].pair >> 16;
        uint32_t rightCp = s.ligaturePairs[li].pair & 0xFFFF;
        uint32_t outCp = s.ligaturePairs[li].ligatureCp;

        bool hasLeft = false, hasRight = false;
        for (uint32_t i = 0; i < cpCount; i++) {
          if (codepoints[i] == leftCp) hasLeft = true;
          if (codepoints[i] == rightCp) hasRight = true;
          if (hasLeft && hasRight) break;
        }
        if (!hasLeft || !hasRight) continue;

        bool hasOut = false;
        for (uint32_t i = 0; i < cpCount; i++) {
          if (codepoints[i] == outCp) {
            hasOut = true;
            break;
          }
        }
        if (!hasOut) {
          codepoints[cpCount++] = outCp;
        }
      }
    }
  }
}

int SdCardFont::prewarmLargestFit(const uint8_t styleIdx, const uint32_t* codepoints, const uint32_t cpCount,
                                  const bool metadataOnly, const bool loadKernLig, const bool accumulate) {
  int missedForStyle = PREWARM_ARENA_TOO_LARGE;
  // The arena is one contiguous block, so a fragmented heap can fail it with
  // ample free bytes. Retry with the estimated largest prefix, backing off
  // if variable-size glyphs made that estimate too large.
  const uint32_t perGlyph =
      styleData(styleIdx).measuredBytesPerGlyph > 0 ? styleData(styleIdx).measuredBytesPerGlyph : 1;
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  const uint32_t arenaBytes = maxAlloc > PREWARM_MAX_ALLOC_RESERVE ? maxAlloc - PREWARM_MAX_ALLOC_RESERVE : 0;
  uint32_t fit = arenaBytes / perGlyph;
  if (fit > cpCount) fit = cpCount;
  while (fit > 0) {
    LOG_DBG("SDCF", "Arena retry: %u -> %u glyphs (%uB/glyph, maxAlloc=%u)", cpCount, fit, perGlyph, maxAlloc);
    missedForStyle = prewarmStyle(styleIdx, codepoints, fit, metadataOnly, loadKernLig, accumulate);
    if (missedForStyle != PREWARM_ARENA_TOO_LARGE) break;
    fit /= 2;
  }
  if (missedForStyle == PREWARM_ARENA_TOO_LARGE) {
    // The ladder ran out: every prefix down to a single glyph failed to find a
    // contiguous arena, so this style renders entirely uncached.
    LOG_ERR("SDCF", "No mini bitmap arena for style %u at any size (%uB/glyph, maxAlloc=%u); %u glyphs uncached",
            styleIdx, perGlyph, ESP.getMaxAllocHeap(), cpCount);
    missedForStyle = static_cast<int>(cpCount);  // nothing resident
  } else {
    missedForStyle += static_cast<int>(cpCount - fit);  // the dropped suffix is absent too
  }
  return missedForStyle;
}

int SdCardFont::prewarm(TextGetter getter, const void* ctx, uint32_t textCount, uint8_t styleMask, bool metadataOnly,
                        bool loadKernLig, bool accumulate) {
  if (!loaded_ || getter == nullptr) return -1;
  styleMask = resolveStyleMask(styleMask);
  if (styleMask == 0) return 0;

  unsigned long startMs = millis();

  const uint32_t cpBudget = !metadataOnly && textCount > 1 ? prewarmCodepointBudget(styleMask) : MAX_PAGE_GLYPHS;
  if (cpBudget == 0) return -1;

  // Extract unique codepoints from the UTF-8 texts (shared across all styles).
  // Dedup uses O(n^2) linear scan — worst case is MAX_PAGE_GLYPHS (512) unique codepoints
  // = ~131K comparisons, but in practice pages contain far fewer unique codepoints so the
  // actual cost is much lower. This is dwarfed by SD I/O that follows. Alternatives (hash
  // set, bitmap) exceed the 256-byte stack limit or add template bloat.
  // Heap-allocated: MAX_PAGE_GLYPHS * 4 = 2048 bytes, too large for stack (limit < 256 bytes)
  std::unique_ptr<uint32_t[]> codepoints(new (std::nothrow) uint32_t[MAX_PAGE_GLYPHS]);
  if (!codepoints) {
    LOG_ERR("SDCF", "Failed to allocate codepoint buffer (%u bytes)", MAX_PAGE_GLYPHS * 4);
    return -1;
  }
  uint32_t cpCount = collectPrewarmCodepoints(getter, ctx, textCount, cpBudget, codepoints.get());

  // Add ligature output codepoints from all styles being prewarmed.
  // Skip during metadata-only prewarm (layout measurement) to avoid loading
  // kern/lig data for all styles upfront (~22KB per style). Kern/lig is
  // loaded per-style in prewarmStyle() during the full render prewarm instead.
  if (!metadataOnly && loadKernLig) addLigatureOutputs(styleMask, codepoints.get(), cpCount);

  // Sort codepoints for ordered interval building
  std::sort(codepoints.get(), codepoints.get() + cpCount);

  // Prewarm each requested style
  int totalMissed = 0;
  for (uint8_t si = 0; si < MAX_STYLES; si++) {
    if (!(styleMask & (1 << si)) || !hasStyle(si)) continue;
    int missedForStyle = prewarmStyle(si, codepoints.get(), cpCount, metadataOnly, loadKernLig, accumulate);
    if (missedForStyle == PREWARM_ARENA_TOO_LARGE) {
      missedForStyle = prewarmLargestFit(si, codepoints.get(), cpCount, metadataOnly, loadKernLig, accumulate);
    }
    totalMissed += missedForStyle;
  }

  stats_.prewarmTotalMs = millis() - startMs;
  return totalMissed;
}

struct SdCardFont::CpGlyphMapping {
  uint32_t codepoint;
  int32_t globalIndex;
};

bool SdCardFont::residentMiniCovers(const PerStyle& s, const uint32_t* codepoints, const uint32_t cpCount,
                                    int& missed) const {
  bool covered = true;
  missed = 0;
  for (uint32_t i = 0; i < cpCount && covered; i++) {
    const uint32_t cp = codepoints[i];
    bool inMini = false;
    for (uint32_t iv = 0; iv < s.miniIntervalCount; iv++) {
      if (cp < s.miniIntervals[iv].first) break;  // intervals sorted ascending
      if (cp <= s.miniIntervals[iv].last) {
        inMini = true;
        break;
      }
    }
    if (inMini) continue;
    if (findGlobalGlyphIndex(s, cp) < 0) {
      missed++;  // not in font coverage: the rebuild couldn't load it either
    } else {
      covered = false;
    }
  }
  return covered;
}

void SdCardFont::addKernToResidentMini(PerStyle& s, const uint8_t styleIdx, const uint32_t* codepoints,
                                       const uint32_t cpCount) {
  auto resident = makeUniqueNoThrow<uint32_t[]>(s.miniGlyphCount);
  uint32_t residentCount = 0;
  if (resident) {
    for (uint32_t iv = 0; iv < s.miniIntervalCount; iv++) {
      for (uint32_t cp = s.miniIntervals[iv].first; cp <= s.miniIntervals[iv].last && residentCount < s.miniGlyphCount;
           cp++) {
        resident[residentCount++] = cp;
      }
    }
  } else {
    LOG_ERR("SDCF", "OOM: resident kern codepoints (%u) for style %u", s.miniGlyphCount, styleIdx);
  }
  const uint32_t* kernCps = resident ? resident.get() : codepoints;
  const uint32_t kernCount = resident ? residentCount : cpCount;
  if (loadStyleKernLigatureData(s)) {
    s.miniKernBuilt = buildMiniKernMatrix(s, kernCps, kernCount) && resident != nullptr;
    applyKernLigaturePointers(s, s.miniData);
  }
}

void SdCardFont::releaseUnderusedMini(PerStyle& s) {
  if (s.miniHysteresisPending && s.miniBitmapCapacity > 0 && s.miniBitmapUsed > 0) {
    s.miniHysteresisPending = false;
    if (s.miniBitmapUsed < s.miniBitmapCapacity - s.miniBitmapCapacity / 4) {
      if (++s.miniUnderuseRuns >= MINI_UNDERUSE_RUNS_BEFORE_FREE) {
        LOG_DBG("SDCF", "mini release (underuse): used=%u cap=%u", s.miniBitmapUsed, s.miniBitmapCapacity);
        freeStyleMiniData(s);
      }
    } else {
      s.miniUnderuseRuns = 0;
    }
  }
}

std::unique_ptr<uint32_t[]> SdCardFont::mergeResidentCodepoints(PerStyle& s, const uint32_t*& codepoints,
                                                                uint32_t& cpCount, bool& metadataOnly) {
  std::unique_ptr<uint32_t[]> unionCps;
  if (s.miniGlyphCount > 0 && s.miniIntervalCount > 0 && ESP.getFreeHeap() < MINI_RETAIN_MIN_FREE_HEAP) {
    // Heap-tight (e.g. a chapter list stacked over an open book). Size-aware:
    // a small union (a UI screen's worth of titles, a few KB) is exactly what
    // stops per-string eviction from re-reading the SD on every repaint, so
    // allow it as long as the estimated arena leaves headroom. Only when the
    // union would crowd the remaining heap (page-scale arenas) drop the
    // retained data and let the caller rebuild request-only: bounded like the
    // pre-merge behavior, and the freed arena gives the small alloc room.
    const uint32_t unionMaxCount = s.miniGlyphCount + cpCount;  // pre-dedup upper bound
    const uint32_t avgBitmapBytes =
        (s.miniBitmapUsed > 0 && s.miniGlyphCount > 0) ? s.miniBitmapUsed / s.miniGlyphCount : 64;
    const uint32_t estArenaBytes = unionMaxCount * (static_cast<uint32_t>(sizeof(EpdGlyph)) + avgBitmapBytes);
    constexpr uint32_t UNION_PRESSURE_HEADROOM = 12 * 1024;
    if (estArenaBytes + UNION_PRESSURE_HEADROOM > ESP.getFreeHeap()) {
      freeStyleMiniData(s);
    }
  }
  if (s.miniGlyphCount > 0 && s.miniIntervalCount > 0) {
    const uint32_t unionMax = s.miniGlyphCount + cpCount;
    unionCps.reset(new (std::nothrow) uint32_t[unionMax]);
    if (unionCps) {
      // Two-way sorted merge: resident stream walks the mini intervals
      // (ascending), request stream is the caller's sorted codepoint array.
      uint32_t n = 0;
      uint32_t ivIdx = 0;
      uint32_t ivCp = s.miniIntervals[0].first;
      bool ivActive = true;
      uint32_t ri = 0;
      while ((ivActive || ri < cpCount) && n < unionMax) {
        uint32_t next;
        if (ivActive && (ri >= cpCount || ivCp <= codepoints[ri])) {
          next = ivCp;
          if (ri < cpCount && codepoints[ri] == ivCp) ri++;
          if (ivCp < s.miniIntervals[ivIdx].last) {
            ivCp++;
          } else if (++ivIdx < s.miniIntervalCount) {
            ivCp = s.miniIntervals[ivIdx].first;
          } else {
            ivActive = false;
          }
        } else {
          next = codepoints[ri++];
        }
        unionCps[n++] = next;
      }
      if (!ivActive && ri >= cpCount && n <= MAX_PAGE_GLYPHS) {
        // A full mini must stay full: a metadata-only request may not drop
        // bitmaps other strings are still rendering from.
        metadataOnly = metadataOnly && s.miniMetadataOnly;
        codepoints = unionCps.get();
        cpCount = n;
      } else {
        unionCps.reset();
      }
    }
  }
  return unionCps;
}

void SdCardFont::buildMiniIntervals(PerStyle& s, const CpGlyphMapping* mappings, const uint32_t validCount) {
  s.miniIntervalCount = 0;
  uint32_t rangeStart = 0;
  for (uint32_t i = 1; i <= validCount; i++) {
    if (i == validCount || mappings[i].codepoint != mappings[i - 1].codepoint + 1) {
      s.miniIntervals[s.miniIntervalCount].first = mappings[rangeStart].codepoint;
      s.miniIntervals[s.miniIntervalCount].last = mappings[i - 1].codepoint;
      s.miniIntervals[s.miniIntervalCount].offset = rangeStart;
      s.miniIntervalCount++;
      rangeStart = i;
    }
  }
}

bool SdCardFont::readMiniGlyphs(HalFile& file, PerStyle& s, const uint8_t styleIdx, const CpGlyphMapping* mappings,
                                const uint32_t* readOrder, const uint32_t validCount, uint32_t& seekCount) {
  // lastReadIndex tracks sequential reads to skip redundant seeks; INT32_MIN guarantees the first iteration always
  // seeks to the correct offset (otherwise when gIdx == 0, the "gIdx != lastReadIndex + 1" check would be false and
  // we'd read from the file's current position — the header — which decodes to a garbage EpdGlyph with a massive
  // advanceX, inflating any word containing that codepoint beyond page width).
  int32_t lastReadIndex = INT32_MIN;
  for (uint32_t i = 0; i < validCount; i++) {
    uint32_t mapIdx = readOrder[i];
    int32_t gIdx = mappings[mapIdx].globalIndex;

    uint32_t fileOff = s.glyphsFileOffset + static_cast<uint32_t>(gIdx) * sizeof(EpdGlyph);
    if (gIdx != lastReadIndex + 1) {
      if (!file.seekSet(fileOff)) {
        LOG_ERR("SDCF", "Prewarm: failed to seek to glyph %d (style %u)", gIdx, styleIdx);
        file.close();
        freeStyleMiniData(s);
        return false;
      }
      seekCount++;
    }
    if (file.read(reinterpret_cast<uint8_t*>(&s.miniGlyphs[mapIdx]), sizeof(EpdGlyph)) != sizeof(EpdGlyph)) {
      LOG_ERR("SDCF", "Prewarm: short glyph read (style %u, glyph %d)", styleIdx, gIdx);
      freeStyleMiniData(s);
      return false;
    }
    if (!glyphEntryValid(s, s.miniGlyphs[mapIdx], mappings[mapIdx].codepoint)) {
      s.miniGlyphs[mapIdx] = blankGlyph(styleIdx);
    }
    lastReadIndex = gIdx;
  }
  return true;
}

SdCardFont::ArenaStatus SdCardFont::prepareMiniBitmap(HalFile& file, PerStyle& s, const uint8_t styleIdx,
                                                      std::unique_ptr<uint32_t[]>& readOrder,
                                                      const uint32_t totalBitmapSize) {
  // Release temporary allocations before replacing the large bitmap so their
  // holes can coalesce with the old arena. Recreate only the small read order.
  if (totalBitmapSize > s.miniBitmapCapacity) {
    readOrder.reset();
    psramDeleteArray(s.miniBitmap);
    s.miniBitmap = nullptr;
    s.miniBitmapCapacity = 0;
    if (ESP.getMaxAllocHeap() < totalBitmapSize) {
      // Growing metadata can split the old bitmap's free region. Reserve the
      // bitmap before rebuilding that metadata; the reserved capacity makes
      // this a single extra pass, with no recursive growth on the next pass.
      freeStyleMiniData(s);
      file = HalFile{};
      if (!arenaLeavesHeadroom(totalBitmapSize)) {
        LOG_DBG("SDCF", "Mini bitmap (%u bytes) would leave too little heap for style %u", totalBitmapSize, styleIdx);
        return ArenaStatus::TooLarge;
      }
      bool bitmapReady = ensureArrayCapacity(s.miniBitmap, s.miniBitmapCapacity, totalBitmapSize);
      if (!bitmapReady && hasAdvanceTable()) {
        // Layout advances are rebuildable; release them before falling back to fewer glyphs.
        const uint32_t largestBefore = ESP.getMaxAllocHeap();
        clearPersistentCache();
        LOG_DBG("SDCF", "Retrying bitmap after advance-cache release: maxAlloc=%u -> %u", largestBefore,
                ESP.getMaxAllocHeap());
        bitmapReady = ensureArrayCapacity(s.miniBitmap, s.miniBitmapCapacity, totalBitmapSize);
      }
      if (!bitmapReady) {
        // Debug, not error: see the last TooLarge return below.
        LOG_DBG("SDCF", "Failed to reserve mini bitmap (%u bytes) for style %u", totalBitmapSize, styleIdx);
        return ArenaStatus::TooLarge;
      }
      LOG_DBG("SDCF", "Reserved bitmap before metadata rebuild (%u bytes)", totalBitmapSize);
      return ArenaStatus::MetadataFreed;
    }
  }
  if (totalBitmapSize > s.miniBitmapCapacity && !arenaLeavesHeadroom(totalBitmapSize)) {
    LOG_DBG("SDCF", "Mini bitmap (%u bytes) would leave too little heap for style %u", totalBitmapSize, styleIdx);
    freeStyleMiniData(s);
    return ArenaStatus::TooLarge;
  }
  if (!ensureArrayCapacity(s.miniBitmap, s.miniBitmapCapacity, totalBitmapSize)) {
    // Not an error on its own: prewarmLargestFit() retries with fewer codepoints
    // and logs an error if none fit.
    LOG_DBG("SDCF", "Mini bitmap arena too large (%u bytes) for style %u", totalBitmapSize, styleIdx);
    freeStyleMiniData(s);
    return ArenaStatus::TooLarge;
  }
  s.miniBitmapUsed = totalBitmapSize;  // underuse-hysteresis signal for the next cache miss
  return ArenaStatus::Ready;
}

bool SdCardFont::readMiniBitmaps(HalFile& file, PerStyle& s, const uint8_t styleIdx, const uint32_t* readOrder,
                                 const uint32_t validCount, uint32_t& seekCount) {
#ifdef BOARD_HAS_PSRAM
  if (!bitmapReadBuffer_ && validCount > 1) bitmapReadBuffer_ = HalMemory::allocatePsram(BITMAP_READ_BYTES);
  uint32_t batchStart = 0;
  uint32_t batchEnd = 0;
#endif
  uint32_t miniBitmapOffset = 0;
  uint32_t lastBitmapEnd = UINT32_MAX;
  for (uint32_t i = 0; i < validCount; i++) {
    uint32_t mapIdx = readOrder[i];
    EpdGlyph& glyph = s.miniGlyphs[mapIdx];

    if (glyph.dataLength == 0) {
      glyph.dataOffset = miniBitmapOffset;
      continue;
    }

    uint32_t fileOff = s.bitmapFileOffset + glyph.dataOffset;
#ifdef BOARD_HAS_PSRAM
    if (bitmapReadBuffer_ && glyph.dataLength <= BITMAP_READ_BYTES) {
      if (fileOff < batchStart || static_cast<uint64_t>(fileOff) + glyph.dataLength > batchEnd) {
        batchStart = fileOff;
        batchEnd = fileOff + glyph.dataLength;
        // Read nearby glyphs together, without pulling large unused font regions from SD.
        for (uint32_t next = i + 1; next < validCount; ++next) {
          const auto& candidate = s.miniGlyphs[readOrder[next]];
          if (!candidate.dataLength) continue;
          const uint64_t start = static_cast<uint64_t>(s.bitmapFileOffset) + candidate.dataOffset;
          const uint64_t end = start + candidate.dataLength;
          if (start > static_cast<uint64_t>(batchEnd) + 1024 ||
              end > static_cast<uint64_t>(batchStart) + BITMAP_READ_BYTES)
            break;
          batchEnd = std::max(batchEnd, static_cast<uint32_t>(end));
        }
        if (batchStart != lastBitmapEnd) {
          if (!file.seekSet(batchStart)) {
            LOG_ERR("SDCF", "Prewarm: failed to seek bitmap batch (style %u)", styleIdx);
            freeStyleMiniData(s);
            return false;
          }
          ++seekCount;
        }
        const size_t bytes = batchEnd - batchStart;
        if (file.read(bitmapReadBuffer_.get(), bytes) != static_cast<int>(bytes)) {
          LOG_ERR("SDCF", "Prewarm: short bitmap batch (style %u)", styleIdx);
          freeStyleMiniData(s);
          return false;
        }
        lastBitmapEnd = batchEnd;
      }
      memcpy(s.miniBitmap + miniBitmapOffset, bitmapReadBuffer_.get() + (fileOff - batchStart), glyph.dataLength);
    } else
#endif
    {
      if (fileOff != lastBitmapEnd) {
        if (!file.seekSet(fileOff)) {
          LOG_ERR("SDCF", "Prewarm: failed to seek to bitmap (style %u)", styleIdx);
          file.close();
          freeStyleMiniData(s);
          return false;
        }
        seekCount++;
      }
      if (file.read(s.miniBitmap + miniBitmapOffset, glyph.dataLength) != static_cast<int>(glyph.dataLength)) {
        LOG_ERR("SDCF", "Prewarm: short bitmap read (style %u)", styleIdx);
        freeStyleMiniData(s);
        return false;
      }
      lastBitmapEnd = fileOff + glyph.dataLength;
    }

    glyph.dataOffset = miniBitmapOffset;
    miniBitmapOffset += glyph.dataLength;
  }
  return true;
}

void SdCardFont::publishMiniData(PerStyle& s, const uint8_t styleIdx, const bool withKernLig) {
  memset(&s.miniData, 0, sizeof(s.miniData));
  s.miniData.bitmap = s.miniBitmap;
  s.miniData.glyph = s.miniGlyphs;
  s.miniData.intervals = s.miniIntervals;
  s.miniData.intervalCount = s.miniIntervalCount;
  s.miniData.advanceY = s.header.advanceY;
  s.miniData.ascender = s.header.ascender;
  s.miniData.descender = s.header.descender;
  s.miniData.is2Bit = s.header.is2Bit;
  if (withKernLig) {
    // A failed kern build leaves the mini kern empty, so the page keeps its ligatures and kerns as none.
    applyKernLigaturePointers(s, s.miniData);
  }
  s.miniData.glyphMissHandler = &SdCardFont::onGlyphMiss;
  s.miniData.glyphMissCtx = &overflowCtx_[styleIdx];
  s.miniData.coverageHandler = &SdCardFont::onCoverageQuery;
  s.miniData.shapeHandler = s.shaper ? &SdCardFont::onShape : nullptr;

  s.epdFont.data = &s.miniData;
}

int SdCardFont::prewarmStyle(uint8_t styleIdx, const uint32_t* codepoints, uint32_t cpCount, bool metadataOnly,
                             bool loadKernLig, bool accumulate) {
  auto& s = styleData(styleIdx);

  // Idle-prewarm hit: mini data persists across PrewarmScopes (resetStyleMiniData
  // keeps it), so when the previous scope -- typically the idle prewarm of this
  // exact page -- already loaded every requested codepoint the font covers, this
  // page needs zero SD reads. A mini built metadata-only cannot serve a full
  // request (no bitmaps). Any uncovered codepoint falls through to the rebuild.
  if (s.miniGlyphCount > 0 && !(s.miniMetadataOnly && !metadataOnly)) {
    int missedInMini = 0;
    if (residentMiniCovers(s, codepoints, cpCount, missedInMini)) {
      // A kern-wanting request (reader path) can subset-hit a mini that a
      // kern-free UI prewarm built: top up the kern matrix and ligatures without
      // re-reading any glyphs. The matrix covers every resident glyph so later
      // subset hits can skip it; a request-only matrix leaves them to rebuild.
      if (!metadataOnly && loadKernLig && !s.miniKernBuilt) {
        addKernToResidentMini(s, styleIdx, codepoints, cpCount);
      }
      return missedInMini;
    }
  }

  // Trim oversized buffers only on a cache miss. Trimming when a scope closes
  // would discard a freshly prefetched page before its actual draw. Count each
  // rebuild once, retaining the arena until several pages use less than 3/4.
  releaseUnderusedMini(s);

  // Incremental callers merge the resident mini's codepoints so the rebuild below
  // accumulates instead of replacing. Screens draw several distinct fallback
  // strings per refresh (file browser rows, chapter lists, the reader status
  // bar after the page scope); replacing meant every string evicted every
  // other string's glyphs, so each measure/draw re-hit the SD forever. With
  // the union, residency converges after one pass and redraws are RAM-only.
  // Over MAX_PAGE_GLYPHS the union is abandoned (request-only rebuild), which
  // bounds mini RAM to the same worst case as a single dense page.
  std::unique_ptr<uint32_t[]> unionCps;
  if (accumulate) unionCps = mergeResidentCodepoints(s, codepoints, cpCount, metadataOnly);

  // Map codepoints to global glyph indices for this style
  auto mappings = makeUniqueNoThrow<CpGlyphMapping[]>(cpCount);
  if (!mappings) {
    LOG_ERR("SDCF", "Failed to allocate mapping array for style %u", styleIdx);
    return static_cast<int>(cpCount);
  }

  uint32_t validCount = 0;
  for (uint32_t i = 0; i < cpCount; i++) {
    int32_t idx = findGlobalGlyphIndex(s, codepoints[i]);
    if (idx >= 0) {
      mappings[validCount].codepoint = codepoints[i];
      mappings[validCount].globalIndex = idx;
      validCount++;
    }
  }
  int missed = static_cast<int>(cpCount - validCount);

  if (validCount == 0) {
    freeStyleMiniData(s);
    s.epdFont.data = &s.stubData;
    return missed;
  }

  // Build mini intervals from sorted codepoints. Reset counts and fall back to the
  // stub until the rebuild completes, but KEEP the existing buffers (keep-if-fits
  // reuse) — the free-and-realloc-per-page pattern here was a primary fragmenter.
  s.miniIntervalCount = 0;
  s.miniGlyphCount = 0;
  s.miniKernLeftEntryCount = 0;
  s.miniKernRightEntryCount = 0;
  s.miniKernLeftClassCount = 0;
  s.miniKernRightClassCount = 0;
  memset(&s.miniData, 0, sizeof(s.miniData));
  s.epdFont.data = &s.stubData;

  if (!ensureArrayCapacity(s.miniIntervals, s.miniIntervalCapacity, validCount)) {
    LOG_ERR("SDCF", "Failed to allocate mini intervals for style %u", styleIdx);
    return static_cast<int>(cpCount);
  }

  buildMiniIntervals(s, mappings.get(), validCount);

  // Mini glyph array (reused across pages when it fits)
  if (!ensureArrayCapacity(s.miniGlyphs, s.miniGlyphCapacity, validCount)) {
    LOG_DBG("SDCF", "Failed to allocate mini glyphs (%u) for style %u", validCount, styleIdx);
    freeStyleMiniData(s);
    return PREWARM_ARENA_TOO_LARGE;
  }
  s.miniGlyphCount = validCount;

  // Build sorted read order for sequential I/O
  auto readOrder = makeUniqueNoThrow<uint32_t[]>(validCount);
  if (!readOrder) {
    LOG_ERR("SDCF", "Failed to allocate read order for style %u", styleIdx);
    freeStyleMiniData(s);
    return static_cast<int>(cpCount);
  }
  for (uint32_t i = 0; i < validCount; i++) readOrder[i] = i;
  std::sort(readOrder.get(), readOrder.get() + validCount,
            [&](uint32_t a, uint32_t b) { return mappings[a].globalIndex < mappings[b].globalIndex; });

  HalFile file;
  if (!Storage.openFileForRead("SDCF", filePath_, file)) {
    LOG_ERR("SDCF", "Failed to reopen .cpfont for prewarm (style %u)", styleIdx);
    freeStyleMiniData(s);
    return static_cast<int>(cpCount);
  }

  unsigned long sdStart = millis();
  uint32_t seekCount = 0;

  if (!readMiniGlyphs(file, s, styleIdx, mappings.get(), readOrder.get(), validCount, seekCount)) {
    return static_cast<int>(cpCount);
  }

  // Mapping is no longer needed once glyph metadata has been read.
  mappings.reset();
  uint32_t totalBitmapSize = 0;

  if (!metadataOnly) {
    // Compute total bitmap size
    for (uint32_t i = 0; i < validCount; i++) {
      totalBitmapSize += s.miniGlyphs[i].dataLength;
    }

    // Rounded up: the retry multiplies this back out to size a glyph set, and a
    // floored figure can yield an arena that still does not fit.
    if (validCount > 0) s.measuredBytesPerGlyph = (totalBitmapSize + validCount - 1) / validCount;

    const ArenaStatus arena = prepareMiniBitmap(file, s, styleIdx, readOrder, totalBitmapSize);
    if (arena == ArenaStatus::TooLarge) return PREWARM_ARENA_TOO_LARGE;
    if (arena == ArenaStatus::MetadataFreed) {
      stats_.sdReadTimeMs += millis() - sdStart;
      stats_.seekCount += seekCount;
      return prewarmStyle(styleIdx, codepoints, cpCount, metadataOnly, loadKernLig, accumulate);
    }

    if (!readOrder) {
      readOrder = makeUniqueNoThrow<uint32_t[]>(validCount);
      if (!readOrder) {
        LOG_ERR("SDCF", "Failed to allocate bitmap read order for style %u", styleIdx);
        freeStyleMiniData(s);
        return static_cast<int>(cpCount);
      }
      for (uint32_t i = 0; i < validCount; i++) readOrder[i] = i;
    }

    // Read bitmap data sorted by file offset
    std::sort(readOrder.get(), readOrder.get() + validCount,
              [&](uint32_t a, uint32_t b) { return s.miniGlyphs[a].dataOffset < s.miniGlyphs[b].dataOffset; });

    if (!readMiniBitmaps(file, s, styleIdx, readOrder.get(), validCount, seekCount)) return static_cast<int>(cpCount);
  }

  uint32_t sdTime = millis() - sdStart;
  readOrder.reset();

  // Full render prewarm: load the persistent kern classes + ligatures (one-time
  // per style, small — the big matrix is NOT loaded here) and then build the
  // per-page mini kern matrix restricted to class pairs reachable from this
  // page's codepoints. Skip during metadata-only prewarm — layout only needs
  // advanceX and the mini kern would be thrown away before rendering.
  bool tablesOk = false;
  bool kernOk = false;
  if (!metadataOnly && loadKernLig) {
    tablesOk = loadStyleKernLigatureData(s);
    if (tablesOk) kernOk = buildMiniKernMatrix(s, codepoints, cpCount);
  }

  // Populate miniData and swap
  s.miniMetadataOnly = metadataOnly;
  s.miniKernBuilt = kernOk;
  s.miniHysteresisPending = !metadataOnly;  // one hysteresis evaluation per rebuild
  publishMiniData(s, styleIdx, tablesOk);

  // Accumulate stats
  stats_.sdReadTimeMs += sdTime;
  stats_.seekCount += seekCount;
  stats_.uniqueGlyphs += validCount;
  stats_.bitmapBytes += totalBitmapSize;

  return missed;
}

// --- Cache management ---

void SdCardFont::clearCache() {
  clearOverflow();
  // Note: advance table is intentionally preserved here. It persists across
  // layout passes so repeated section indexing amortizes SD reads. Use
  // clearPersistentCache() to wipe it.
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    if (!hasStyle(i)) continue;
    resetStyleMiniData(styleData(i));
    applyGlyphMissCallback(i);
  }
}

void SdCardFont::releaseRenderCaches() {
  clearOverflow();
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    if (!hasStyle(i)) continue;
    freeStyleMiniData(styleData(i));
    applyGlyphMissCallback(i);
  }
}

// --- Advance table ---

void SdCardFont::clearPersistentCache() {
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    psramDeleteArray(advanceTable_[i]);
    advanceTable_[i] = nullptr;
    advanceTableSize_[i] = 0;
  }
  // The kern/ligature class maps are the same kind of persistent measurement cache (~3KB per
  // loaded style) and reload from SD with one seek+read on the next ensure. Critically, they
  // load lazily DURING reading, which plants them in the middle of the region the font pages
  // and glyph slab occupy -- a later emergency release then frees around them and the two
  // freed halves cannot coalesce. Measured on device: the same releaseAllFontMemory that
  // lifts maxAlloc 61428 -> 102388 at book-open time (kern not yet loaded) moves it by ZERO
  // mid-read with kern resident. Every use site null-checks or re-ensures, so freeing here
  // is safe at any point outside an in-flight measurement.
  //
  // The mini arenas must go too: clearCache() routes through resetStyleMiniData(), whose
  // retention bet keeps the bitmap/glyph arenas whenever TOTAL free heap is comfortable --
  // but the emergency caller's problem is CONTIGUITY, not total free. Measured on device:
  // free=103768 with maxAlloc pinned at 47092 while the retained arenas (high-water sized by
  // the densest page) sat mid-region. The retention bet stays for the per-page reset path;
  // the emergency path forfeits it.
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    if (!hasStyle(i)) continue;
    freeStyleKernLigatureData(styleData(i));
    freeStyleMiniData(styleData(i));
    applyGlyphMissCallback(i);
  }
}

bool SdCardFont::advanceTableLookup(uint8_t styleIdx, uint32_t codepoint, uint16_t* outAdvance) const {
  const AdvanceEntry* table = advanceTable_[styleIdx];
  const uint32_t size = advanceTableSize_[styleIdx];
  if (!table || size == 0) return false;
  uint32_t lo = 0, hi = size;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (table[mid].codepoint < codepoint) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo < size && table[lo].codepoint == codepoint) {
    if (outAdvance) *outAdvance = table[lo].advanceX;
    return true;
  }
  return false;
}

void SdCardFont::mergeIntoAdvanceTable(uint8_t styleIdx, const AdvanceEntry* sortedNew, uint32_t newCount) {
  if (newCount == 0) return;
  const uint32_t oldSize = advanceTableSize_[styleIdx];
  if (oldSize >= ADVANCE_CACHE_LIMIT) return;  // already full

  // Cap the merged size at ADVANCE_CACHE_LIMIT. Anything past the cap is
  // dropped from the tail of the sorted merge — a deterministic, bounded loss
  // that doesn't bias which codepoints get cached on subsequent passes.
  uint32_t mergedCap = oldSize + newCount;
  if (mergedCap > ADVANCE_CACHE_LIMIT) mergedCap = ADVANCE_CACHE_LIMIT;

  AdvanceEntry* merged = psramNewArray<AdvanceEntry>(mergedCap);
  if (!merged) {
    LOG_ERR("SDCF", "mergeIntoAdvanceTable: alloc failed (%u entries) style %u", mergedCap, styleIdx);
    return;
  }
  // TEMP diagnostics for the vertical-build heap collapse (strip with the rest)
  LOG_DBG("SDCF", "advance merge: style %u %u+%u -> %u entries, maxAlloc=%u", styleIdx, oldSize, newCount, mergedCap,
          ESP.getMaxAllocHeap());

  const AdvanceEntry* a = advanceTable_[styleIdx];
  const AdvanceEntry* b = sortedNew;
  uint32_t i = 0, j = 0, k = 0;
  while (k < mergedCap && (i < oldSize || j < newCount)) {
    if (i < oldSize && (j >= newCount || a[i].codepoint <= b[j].codepoint)) {
      merged[k++] = a[i++];
    } else {
      merged[k++] = b[j++];
    }
  }

  psramDeleteArray(advanceTable_[styleIdx]);
  advanceTable_[styleIdx] = merged;
  advanceTableSize_[styleIdx] = k;
}

bool SdCardFont::hasAdvanceTable() const {
  for (uint8_t i = 0; i < MAX_STYLES; i++) {
    if (advanceTable_[i]) return true;
  }
  return false;
}

uint16_t SdCardFont::getAdvance(uint32_t codepoint, uint8_t style) const {
  style &= (MAX_STYLES - 1);
  if (isUniformFullWidth(codepoint) && fullWidthAdvance_[style] != 0) return fullWidthAdvance_[style];
  if (!advanceTable_[style]) return 0;
  const AdvanceEntry* table = advanceTable_[style];
  const uint32_t size = advanceTableSize_[style];
  // Binary search sorted by codepoint
  uint32_t lo = 0, hi = size;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (table[mid].codepoint < codepoint) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo < size && table[lo].codepoint == codepoint) {
    return table[lo].advanceX;
  }
  return 0;
}

// Given a sorted array of unique codepoints, resolve glyph indices per style,
// batch-read advanceX from SD, and merge into the persistent advance table.
// Caller owns the codepoints buffer.
int SdCardFont::fetchAdvancesForCodepoints(uint32_t* codepoints, uint32_t cpCount, uint8_t styleMask) {
  int totalMissed = 0;
  for (uint8_t si = 0; si < MAX_STYLES; si++) {
    if (!(styleMask & (1 << si)) || !hasStyle(si)) continue;
    const auto& s = styleData(si);

    // Stop fetching once the cache is full — further inserts would be dropped
    // by the merge anyway. The renderer fast path tolerates missing entries
    // (returns 0); the slow path is still correct for those codepoints.
    if (advanceTableSize_[si] >= ADVANCE_CACHE_LIMIT) continue;
    // Every codepoint already cached: skip the scratch buffers and the replacement-glyph lookup.
    if (std::all_of(codepoints, codepoints + cpCount,
                    [&](const uint32_t cp) { return advanceTableLookup(si, cp, nullptr); })) {
      continue;
    }

    // For each codepoint in `codepoints`, skip those already cached, then
    // resolve to a glyph index. Build a parallel array sorted by glyph index
    // for sequential SD reads.
    struct CpIdx {
      uint32_t codepoint;
      int32_t glyphIndex;
    };
    std::unique_ptr<CpIdx[]> mappings(new (std::nothrow) CpIdx[cpCount]);
    if (!mappings) {
      LOG_ERR("SDCF", "buildAdvanceTable: failed to allocate mappings for style %u", si);
      totalMissed += cpCount;
      continue;
    }

    uint32_t needCount = 0;
    uint32_t missedThisStyle = 0;
    const int32_t replacementIdx = findGlobalGlyphIndex(s, REPLACEMENT_GLYPH);
    bool fullWidthProbePending = false;
    for (uint32_t i = 0; i < cpCount; i++) {
      const uint32_t cp = codepoints[i];
      if (isUniformFullWidth(cp)) {
        // One representative per style is enough -- getAdvance() serves the whole range from
        // fullWidthAdvance_. Without this a Japanese chapter fetched thousands of per-kanji
        // records (the dominant indexing cost measured on device).
        if (fullWidthAdvance_[si] != 0 || fullWidthProbePending) continue;
        fullWidthProbePending = true;  // let exactly this one through to the SD read below
      }
      if (utf8IsInvisibleFormat(cp)) continue;            // zero advance, drawn as nothing
      if (advanceTableLookup(si, cp, nullptr)) continue;  // already cached
      int32_t idx = findGlobalGlyphIndex(s, cp);
      if (idx < 0) {
        if (replacementIdx < 0) {
          missedThisStyle++;
          continue;
        }
        idx = replacementIdx;
      }
      mappings[needCount].codepoint = cp;
      mappings[needCount].glyphIndex = idx;
      needCount++;
    }
    totalMissed += static_cast<int>(missedThisStyle);

    if (needCount == 0) continue;

    // Sort by glyph index so SD reads are mostly sequential.
    std::sort(mappings.get(), mappings.get() + needCount,
              [](const CpIdx& a, const CpIdx& b) { return a.glyphIndex < b.glyphIndex; });

    // Open file once and read advanceX for each needed glyph.
    HalFile file;
    if (!Storage.openFileForRead("SDCF", filePath_, file)) {
      LOG_ERR("SDCF", "buildAdvanceTable: failed to open .cpfont for style %u", si);
      continue;
    }

    std::unique_ptr<AdvanceEntry[]> staged(new (std::nothrow) AdvanceEntry[needCount]);
    if (!staged) {
      LOG_ERR("SDCF", "buildAdvanceTable: failed to allocate staging for style %u", si);
      file.close();
      continue;
    }

    uint32_t fetched = 0;
    EpdGlyph tempGlyph;
    int32_t lastReadIndex = INT32_MIN;
    for (uint32_t i = 0; i < needCount; i++) {
      int32_t gIdx = mappings[i].glyphIndex;
      uint32_t fileOff = s.glyphsFileOffset + static_cast<uint32_t>(gIdx) * sizeof(EpdGlyph);
      if (gIdx != lastReadIndex + 1) {
        if (!file.seekSet(fileOff)) {
          LOG_ERR("SDCF", "buildAdvanceTable: failed to seek to glyph %d (style %u)", gIdx, si);
          break;
        }
      }
      if (file.read(reinterpret_cast<uint8_t*>(&tempGlyph), sizeof(EpdGlyph)) != sizeof(EpdGlyph)) {
        LOG_ERR("SDCF", "buildAdvanceTable: short glyph read (style %u, glyph %d)", si, gIdx);
        break;
      }
      lastReadIndex = gIdx;
      staged[fetched].codepoint = mappings[i].codepoint;
      staged[fetched].advanceX =
          glyphEntryValid(s, tempGlyph, mappings[i].codepoint) ? tempGlyph.advanceX : fullWidthAdvance_[si];
      fetched++;
    }
    file.close();

    if (fetched > 0) {
      for (uint32_t i = 0; i < fetched; i++) {
        if (fullWidthAdvance_[si] == 0 && isUniformFullWidth(staged[i].codepoint) && staged[i].advanceX != 0) {
          fullWidthAdvance_[si] = staged[i].advanceX;
        }
      }
      // Sort staged by codepoint, then merge into the persistent table.
      std::sort(staged.get(), staged.get() + fetched,
                [](const AdvanceEntry& a, const AdvanceEntry& b) { return a.codepoint < b.codepoint; });
      mergeIntoAdvanceTable(si, staged.get(), fetched);
    }

    LOG_DBG("SDCF", "Advance table style %u: +%u from SD, total=%u/%u", si, fetched, advanceTableSize_[si],
            ADVANCE_CACHE_LIMIT);
  }

  return totalMissed;
}

int SdCardFont::buildAdvanceTablePacked(const char* const* segments, const size_t* segmentLens,
                                        const size_t segmentCount, const bool includeSpace, const bool includeHyphen,
                                        uint8_t styleMask, const char* extraText) {
  if (!loaded_) return -1;
  styleMask = resolveStyleMask(styleMask);
  if (styleMask == 0) return 0;

  unsigned long startMs = millis();

  // +2 reserved slots for space and hyphen injected after the main scan.
  static constexpr uint32_t MAX_UNIQUE_CODEPOINTS = 4096;
  // Headroom for the one-time Latin seed below, which appends ~380 codepoints the text itself
  // may not contain.
  static constexpr uint32_t SEED_HEADROOM = 384;
  // Sized from the text, not from the 4096 ceiling. A UTF-8 byte count is an upper bound on
  // characters, hence on unique codepoints, so a 300-byte paragraph needs ~1.2KB rather than
  // 16KB. Asking for 16KB speculatively was worse than failing: during a vertical build it is
  // served out of the front of the largest block (~27KB after the reader's pre-render font
  // release), the persistent advance table is then allocated behind it in that same block, and
  // freeing the temp leaves the region permanently split -- 27.6KB collapsed to 5.9KB on device,
  // after which the 23KB styled-block table could never be served and the section build failed.
  uint32_t cpCap = SEED_HEADROOM;
  for (size_t seg = 0; seg < segmentCount; ++seg) {
    if (segmentLens[seg] >= MAX_UNIQUE_CODEPOINTS) {
      cpCap = MAX_UNIQUE_CODEPOINTS;
      break;
    }
    cpCap += static_cast<uint32_t>(segmentLens[seg]);
    if (cpCap >= MAX_UNIQUE_CODEPOINTS) {
      cpCap = MAX_UNIQUE_CODEPOINTS;
      break;
    }
  }
  if (extraText) {
    const size_t extraLen = strlen(extraText);
    cpCap = extraLen >= MAX_UNIQUE_CODEPOINTS - cpCap ? MAX_UNIQUE_CODEPOINTS : cpCap + extraLen;
  }
  uint32_t* codepoints = new (std::nothrow) uint32_t[cpCap + 2];
  if (!codepoints && cpCap > SEED_HEADROOM) {
    cpCap = SEED_HEADROOM;
    codepoints = new (std::nothrow) uint32_t[cpCap + 2];
  }
  if (!codepoints) {
    LOG_ERR("SDCF", "buildAdvanceTable: failed to allocate codepoint buffer (%u bytes)", cpCap * 4);
    return -1;
  }
  uint32_t cpCount = 0;
  bool hitCap = false;

  // Each segment holds consecutive NUL-terminated words; walk word by word.
  for (size_t seg = 0; seg < segmentCount && !hitCap; ++seg) {
    const char* p = segments[seg];
    const char* const end = p + segmentLens[seg];
    while (p < end && !hitCap) {
      hitCap = collectUniqueCodepoints(p, codepoints, cpCount, cpCap);
      p += strlen(p) + 1;
    }
  }
  if (extraText && !hitCap) {
    hitCap = collectUniqueCodepoints(extraText, codepoints, cpCount, cpCap);
  }

  if (includeSpace && std::none_of(codepoints, codepoints + cpCount, [](uint32_t c) { return c == ' '; }))
    codepoints[cpCount++] = ' ';
  if (includeHyphen && std::none_of(codepoints, codepoints + cpCount, [](uint32_t c) { return c == '-'; }))
    codepoints[cpCount++] = '-';

  if (hitCap) {
    LOG_ERR("SDCF", "buildAdvanceTable: unique codepoint cap (%u) hit, layout may be approximate", cpCap);
  }

  // One-time Latin seed: layout calls this per paragraph with that paragraph's handful of new
  // codepoints, which turned chapter indexing into ~100 open/seek/close cycles fetching 1-6
  // records each (measured on device). Front-loading the common Latin ranges into the FIRST
  // fetch turns that into one mostly-sequential bulk read; later calls find everything cached
  // and return before touching the card. Seeds are filtered by actual coverage so a CJK-only
  // font doesn't cache replacement-glyph advances for Latin it can't render.
  if (advanceTableSize_[0] == 0 && !hitCap) {
    static constexpr struct {
      uint32_t first, last;
    } kSeedRanges[] = {
        {0x20, 0x7E},      // ASCII
        {0xA0, 0xFF},      // Latin-1 (French/German accents)
        {0x2010, 0x2027},  // dashes, curly quotes, ellipsis
        {0x3000, 0x303F},  // CJK punctuation (、。「」 -- not em-uniform, so not shortcut-able)
        {0xFF01, 0xFF5E},  // fullwidth forms (！？ etc.)
    };
    for (const auto& r : kSeedRanges) {
      for (uint32_t cp = r.first; cp <= r.last && cpCount < cpCap; cp++) {
        if (coversCodepoint(cp, 0)) codepoints[cpCount++] = cp;
      }
    }
  }

  std::sort(codepoints, codepoints + cpCount);
  int totalMissed = fetchAdvancesForCodepoints(codepoints, cpCount, styleMask);
  delete[] codepoints;
  stats_.prewarmTotalMs = millis() - startMs;
  return totalMissed;
}

int SdCardFont::buildAdvanceTable(const char* utf8Text, uint8_t styleMask, const char* extraText) {
  const size_t len = strlen(utf8Text);
  return buildAdvanceTablePacked(&utf8Text, &len, 1, false, false, styleMask, extraText);
}

// --- Stats ---

void SdCardFont::logStats(const char* label) {
  LOG_DBG("SDCF", "[%s] total=%ums sd_read=%ums seeks=%u glyphs=%u bitmap=%u bytes", label, stats_.prewarmTotalMs,
          stats_.sdReadTimeMs, stats_.seekCount, stats_.uniqueGlyphs, stats_.bitmapBytes);
}

void SdCardFont::resetStats() { stats_ = Stats{}; }

// --- Public accessors ---

EpdFont* SdCardFont::getEpdFont(uint8_t style) {
  style &= (MAX_STYLES - 1);
  if (!hasStyle(style)) return nullptr;
  return &styleData(style).epdFont;
}

bool SdCardFont::hasStyle(uint8_t style) const { return styleSlots_[style & (MAX_STYLES - 1)] != 0; }

uint8_t SdCardFont::resolveStyle(uint8_t style) const {
  static const uint8_t kFallbacks[MAX_STYLES][MAX_STYLES] = {
      // REGULAR: REGULAR -> BOLD -> ITALIC -> BOLD_ITALIC
      {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC, EpdFontFamily::BOLD_ITALIC},
      // BOLD: BOLD -> REGULAR -> BOLD_ITALIC -> ITALIC
      {EpdFontFamily::BOLD, EpdFontFamily::REGULAR, EpdFontFamily::BOLD_ITALIC, EpdFontFamily::ITALIC},
      // ITALIC: ITALIC -> REGULAR -> BOLD_ITALIC -> BOLD
      {EpdFontFamily::ITALIC, EpdFontFamily::REGULAR, EpdFontFamily::BOLD_ITALIC, EpdFontFamily::BOLD},
      // BOLD_ITALIC: BOLD_ITALIC -> BOLD -> ITALIC -> REGULAR
      {EpdFontFamily::BOLD_ITALIC, EpdFontFamily::BOLD, EpdFontFamily::ITALIC, EpdFontFamily::REGULAR},
  };

  const uint8_t styleBits = style & (MAX_STYLES - 1);
  for (uint8_t candidate : kFallbacks[styleBits]) {
    if (hasStyle(candidate)) return candidate;
  }
  return EpdFontFamily::REGULAR;
}

uint8_t SdCardFont::resolveStyleMask(uint8_t styleMask) const {
  uint8_t resolvedMask = 0;
  for (uint8_t si = 0; si < MAX_STYLES; si++) {
    if (styleMask & (1 << si)) {
      resolvedMask |= static_cast<uint8_t>(1u << resolveStyle(si));
    }
  }
  return resolvedMask;
}

// --- On-demand glyph loading (overflow buffer) ---

const EpdGlyph* SdCardFont::onGlyphMiss(void* ctx, uint32_t codepoint) {
  auto* oc = static_cast<OverflowContext*>(ctx);
  auto* self = oc->self;
  uint8_t styleIdx = oc->styleIdx;

  if (!self->loaded_ || styleIdx >= MAX_STYLES || !self->hasStyle(styleIdx)) return nullptr;
  const auto& s = self->styleData(styleIdx);
  if (!s.hasCoverageIndex()) return nullptr;

  // Check overflow cache first (matching both codepoint and style)
  for (uint32_t i = 0; i < self->overflowCount_; i++) {
    if (self->overflow_[i].codepoint == codepoint && self->overflow_[i].styleIdx == styleIdx) {
      return &self->overflow_[i].glyph;
    }
  }

  // Look up global glyph index via full intervals
  int32_t globalIdx = self->findGlobalGlyphIndex(s, codepoint);
  if (globalIdx < 0) {
    // Once per codepoint, not once per lookup: a font missing a character common in the text is
    // asked for it on every measure and every draw, which put 104 identical lines in one book open
    // for two codepoints. The repeats carry no information the first line does not.
    if (self->noteMissingCodepoint(codepoint)) {
      LOG_DBG("SDCF", "Overflow: missing codepoint U+%04X in active intervals (style %u)", codepoint, styleIdx);
    }
    return nullptr;
  }

  // Pick overflow slot (ring buffer). Read into temporaries first so the
  // existing slot stays valid if SD I/O fails. Bookkeeping (count/next)
  // is deferred until after all I/O succeeds to avoid inconsistent state.
  uint32_t slot = self->overflowNext_;
  bool wasAtCapacity = (self->overflowCount_ == OVERFLOW_CAPACITY);

  // Read glyph metadata into temporary. The shared handle skips the per-miss file open
  // (~5-8ms of FAT walk) that dominated mid-build early renders. The lock keeps this
  // seek+read sequence atomic against any other task using the handle.
  FontFileLock fontFileLock(self->fontFileMutex_);
  if (!self->ensureFontFile()) {
    LOG_ERR("SDCF", "Overflow: failed to open .cpfont");
    return nullptr;
  }
  HalFile& file = self->fontFile_;

  EpdGlyph tempGlyph = {};
  uint32_t glyphFileOff = s.glyphsFileOffset + static_cast<uint32_t>(globalIdx) * sizeof(EpdGlyph);
  if (!file.seekSet(glyphFileOff)) {
    LOG_ERR("SDCF", "Overflow: failed to seek to glyph for U+%04X style %u", codepoint, styleIdx);
    file.close();
    return nullptr;
  }
  if (file.read(reinterpret_cast<uint8_t*>(&tempGlyph), sizeof(EpdGlyph)) != sizeof(EpdGlyph)) {
    LOG_ERR("SDCF", "Overflow: failed to read glyph metadata for U+%04X style %u", codepoint, styleIdx);
    file.close();
    return nullptr;
  }
  if (!self->glyphEntryValid(s, tempGlyph, codepoint)) tempGlyph = self->blankGlyph(styleIdx);

  // Read bitmap data into temporary (if any)
  uint8_t* tempBitmap = nullptr;
  if (tempGlyph.dataLength > 0) {
    tempBitmap = psramNewArray<uint8_t>(tempGlyph.dataLength);
    if (!tempBitmap) {
      LOG_ERR("SDCF", "Overflow: failed to allocate %u bytes for U+%04X bitmap", tempGlyph.dataLength, codepoint);
      return nullptr;
    }
    if (!file.seekSet(s.bitmapFileOffset + tempGlyph.dataOffset)) {
      LOG_ERR("SDCF", "Overflow: failed to seek to bitmap for U+%04X", codepoint);
      psramDeleteArray(tempBitmap);
      file.close();
      return nullptr;
    }
    if (file.read(tempBitmap, tempGlyph.dataLength) != static_cast<int>(tempGlyph.dataLength)) {
      LOG_ERR("SDCF", "Overflow: failed to read bitmap for U+%04X", codepoint);
      psramDeleteArray(tempBitmap);
      return nullptr;
    }
  }

  // Slot count alone does not bound the memory: a CJK bitmap is several times a Latin one, so a
  // ring sized for a line of Latin text holds several times as many bytes in kanji. Over budget,
  // drop the whole ring rather than evicting individual entries -- the lookup above scans the
  // dense prefix 0..overflowCount_, so selective eviction would have to compact the array, and a
  // full reset keeps that invariant free. Coarse, but it only triggers on large-glyph text, where
  // the ring is refilling from a fresh working set anyway. Latin body text (~60 bytes a glyph)
  // never reaches the budget.
  if (self->overflowBytes_ + tempGlyph.dataLength > OVERFLOW_BYTE_BUDGET) {
    self->clearOverflow();
    slot = 0;
    wasAtCapacity = false;
  }
  // All reads succeeded — commit to slot and advance ring buffer
  if (wasAtCapacity) {
    // Give back the evicted glyph's bytes. Without this overflowBytes_ counted every glyph the
    // ring had EVER loaded rather than what it holds, so ~16 CJK glyphs crossed the budget above
    // and wiped the whole ring -- and a page whose overflow set is larger than that then re-read
    // the same kanji from SD on every single render (device: 30 glyphs, ~120ms of SD I/O a page).
    self->overflowBytes_ -= self->overflow_[slot].glyph.dataLength;
    psramDeleteArray(self->overflow_[slot].bitmap);
  } else {
    self->overflowCount_++;
  }
  self->overflowBytes_ += tempGlyph.dataLength;
  self->overflowNext_ = (slot + 1) % OVERFLOW_CAPACITY;
  self->overflow_[slot].glyph = tempGlyph;
  self->overflow_[slot].bitmap = tempBitmap;
  self->overflow_[slot].codepoint = codepoint;
  self->overflow_[slot].styleIdx = styleIdx;

  // One line per glyph buried the log for an ordinary CJK page (~22 arena misses, 67 over three
  // page turns), and the per-glyph detail only matters when the ring is thrashing -- re-reading
  // glyphs it had already cached. A periodic count says the same thing: a healthy page prints a
  // line or two, a thrashing one prints a count climbing far past the page's own glyph total.
  if (++self->overflowLoads_ % 16 == 1) {
    LOG_DBG("SDCF", "Overflow: %u glyph(s) loaded on demand (latest U+%04X, slot %u/%u, %s)", self->overflowLoads_,
            codepoint, slot, OVERFLOW_CAPACITY, self->filePath_);
  }

  return &self->overflow_[slot].glyph;
}

bool SdCardFont::isOverflowGlyph(const EpdGlyph* glyph) const {
  for (uint32_t i = 0; i < overflowCount_; i++) {
    if (&overflow_[i].glyph == glyph) return true;
  }
  return false;
}

const uint8_t* SdCardFont::getOverflowBitmap(const EpdGlyph* glyph) const {
  for (uint32_t i = 0; i < overflowCount_; i++) {
    if (&overflow_[i].glyph == glyph) {
      return overflow_[i].bitmap;
    }
  }
  return nullptr;
}

SdCardFont* SdCardFont::fromMissCtx(void* ctx) { return static_cast<OverflowContext*>(ctx)->self; }
