#pragma once

#include <EpdFontFamily.h>
#include <HalDisplay.h>
#include <HalMemory.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <cmath>

namespace BidiUtils {
// Paragraph base direction for the Unicode BiDi algorithm (UAX#9).
// AUTO: scan text for first strong directional character (P2/P3 rules)
// LTR:  force left-to-right paragraph embedding level
// RTL:  force right-to-left paragraph embedding level
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
}  // namespace BidiUtils

class FontCacheManager;
class SdCardFont;
class TtfEpdFont;

#include <array>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Bitmap.h"

namespace glyphBitmap {
struct Frame;
}

// GfxRenderer::drawMask() exists (lets adapters test for it). Only on the
// gray-UI board, the one it has been checked on; every other board keeps the
// per-pixel bitmap path it had.
#if CROSSPOINT_GRAY_UI
#define GFX_RENDERER_HAS_DRAW_MASK 1
#endif

// Color representation: uint8_t mapped to 4x4 Bayer matrix dithering levels
// 0 = transparent, 1-16 = gray levels (white to black)
enum Color : uint8_t { Clear = 0x00, White = 0x01, LightGray = 0x05, DarkGray = 0x0A, Black = 0x10 };

class GfxRenderer {
 public:
  // The scales (8.8 fixed point, 256 = as is) a fallback font is drawn at in place of a primary
  // of another size: its own glyphs, and those it takes from its own fallback family.
  struct FallbackScale {
    uint16_t cjk = 256;
    uint16_t nonCjk = 256;
    bool identity() const { return cjk == 256 && nonCjk == 256; }
  };
  // A font id drawn at a fixed scale (8.8 fixed point, 256 = as is): its own glyphs at `own`,
  // those it takes from its fallback family at `fallback`. Lets one bitmap face serve as a
  // larger reader size, and makes a UI face draw what it borrows at its own size.
  struct FaceScale {
    uint16_t own = 256;
    uint16_t fallback = 256;
    // A UI face: every glyph from outside the face lands at the fallback cut's scaled size, even
    // one from another font (an SD font at the reader's size). Off for reader faces, whose
    // global fallback is the book's own CJK font at the reader's size.
    bool sizeFallbacks = false;
    // A partial reader face (kana but not every kanji): what it borrows from a font of another
    // size, the 12pt built-in, is drawn at the face's own em, as if the face carried it.
    bool matchOwnEm = false;
    // A UI face at its own size still sizes what it borrows, so it is not an identity.
    bool identity() const { return own == 256 && fallback == 256 && !sizeFallbacks && !matchOwnEm; }
  };
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  enum class DitherMode { Replace, PreserveInk };

  // Logical screen orientation from the perspective of callers
  enum Orientation {
    Portrait,                  // 480x800 logical coordinates (current default)
    LandscapeClockwise,        // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    PortraitInverted,          // 480x800 logical coordinates, inverted
    LandscapeCounterClockwise  // 800x480 logical coordinates, native panel orientation
  };

#if CROSSPOINT_HIRES_UI_ICONS
  // A square 1-bit icon (`sourceSize` pixels a side) and the same artwork at
  // `hiResSize`, in the same bit layout. An icon matches a row when it has the
  // source's size and bytes.
  struct HiResIcon {
    const uint8_t* source;
    const uint8_t* hiRes;
    uint8_t sourceSize;
    uint8_t hiResSize;
  };
#endif

 private:
  static constexpr float uiScale_ = HalDisplay::UI_SCALE;
#if CROSSPOINT_HIRES_UI_ICONS
  const HiResIcon* hiResIcons_ = nullptr;
  size_t hiResIconCount_ = 0;
  const HiResIcon* hiResIcon(const uint8_t* bits, int size) const;
#endif
#if CROSSPOINT_UI_SCALE
  // Per task: input measures the screen while the render task is in a PhysicalScope.
  static inline thread_local bool uiScaleActive_ = uiScale_ != 1.0f;
#else
  static constexpr bool uiScaleActive_ = false;
#endif
  static int sp(const int v) { return static_cast<int>(lroundf(static_cast<float>(v) * uiScale_)); }
  static int lp(const int v) { return static_cast<int>(lroundf(static_cast<float>(v) / uiScale_)); }
  // Line widths never scale below one physical pixel.
  static int spw(const int v) { return v <= 0 ? v : std::max(1, sp(v)); }
  // Letter spacing travels as int8_t through the text calls.
  static int8_t spTracking(const int8_t v) { return static_cast<int8_t>(std::clamp(sp(v), -128, 127)); }
  static void spRect(int& x, int& y, int& w, int& h) {
    const int x1 = sp(x + w), y1 = sp(y + h);
    x = sp(x);
    y = sp(y);
    w = x1 - x;
    h = y1 - y;
  }
  void drawIconScaled(const uint8_t bitmap[], int x, int y, int size, int outSize) const;
#if CROSSPOINT_GRAY_UI
  // One physical pixel of a scaled mask at `coverage` / 256: inked from half
  // coverage, and during a gray frame recorded at its real level.
  void plotCoverage(int x, int y, bool black, int coverage) const;
#endif
  void drawImageScaled(const uint8_t bitmap[], int x, int y, int width, int height, int outWidth, int outHeight) const;

  static constexpr size_t BW_BUFFER_CHUNK_SIZE = 8000;  // 8KB chunks to allow for non-contiguous memory

  HalDisplay& display;
  RenderMode renderMode;
  mutable bool absoluteGrayPlanes = false;
  bool ditherImagesInBw = false;
  Orientation orientation;
  bool fadingFix;
  uint8_t* frameBuffer = nullptr;
  uint32_t frameBufferLoans = 0;
  uint16_t panelWidth = HalDisplay::DISPLAY_WIDTH;
  uint16_t panelHeight = HalDisplay::DISPLAY_HEIGHT;
  uint16_t panelWidthBytes = HalDisplay::DISPLAY_WIDTH_BYTES;
  uint32_t frameBufferSize = HalDisplay::BUFFER_SIZE;
  std::vector<uint8_t*> bwBufferChunks;
  std::map<int, EpdFontFamily> fontMap;
  // Mutable because ensureSdCardFontReady() is const (called from layout code
  // that holds a const GfxRenderer&) but triggers SD card reads and heap
  // allocation inside the SdCardFont objects. Same pragmatic compromise as
  // fontCacheManager_ below.
  mutable std::map<int, SdCardFont*> sdCardFonts_;
  // The SD font a string measured under `fontId` actually resolves to: that font, or the SD
  // fallback registered for a built-in primary. See the definition for why this matters.
  SdCardFont* sdFontForWarmup(int fontId) const;
  // Fills the advance table of `font` (null for a vector fontId), then the companion's when `font`
  // lacks a character of the text.
  void warmAdvances(SdCardFont* font, int fontId, const char* const* segments, const size_t* segmentLens,
                    size_t segmentCount, bool includeSpace, bool includeHyphen, uint8_t styleMask) const;
  SdCardFont* fallbackSdFont_ = nullptr;
  // TTF (vector) fonts: rebuilt per page by ensureSdCardFontReady(). Mutable for
  // the same reason as sdCardFonts_ (const layout path triggers a rebuild).
  mutable std::map<int, TtfEpdFont*> ttfFonts_;

#if CROSSPOINT_VECTOR_FONTS
  // Text drawn larger or smaller than its vector font (CSS font-size, headings) is drawn from a
  // copy of the font rasterized at that size; other fonts draw the scaled bitmap. Layout still
  // measures with the registered font; only the glyph images change.
  struct SizedVectorFace {
    const TtfEpdFont* root = nullptr;
    uint16_t pointSize = 0;
    TtfEpdFont* font = nullptr;  // owned; nullptr with root set = creating it failed
    uint32_t lastUse = 0;
  };
  // E.g. h1-h3 and a span; more sizes than this on one page rebuild faces in turn.
  static constexpr size_t SIZED_VECTOR_FACE_SLOTS = 8;
  mutable SizedVectorFace sizedVectorFaces_[SIZED_VECTOR_FACE_SLOTS];
  mutable uint32_t sizedVectorClock_ = 0;
#endif
  // Frees the copies made from `root`; nullptr frees all of them.
  void releaseSizedVectorFaces(const TtfEpdFont* root) const;

  // Mutable because drawText() is const but needs to delegate scan-mode
  // recording to the (non-const) FontCacheManager. Same pragmatic compromise
  // as before, concentrated in a single pointer instead of four fields.
  mutable FontCacheManager* fontCacheManager_ = nullptr;

  // Panel-residue hint for the sleep path: FAST refreshes and grayscale plane
  // writes leave charge that ONE sleep-time HALF pass cannot fully scrub, and a
  // sleep screen freezes that residue on the glass for hours (grain across an
  // image page, the negative ghost of a popup). HALF/FULL passes reset it.
  // Tracked here because the display methods are the one place every refresh
  // funnels through; mutable for the same reason as the fields below (the
  // display path is const).
  mutable bool panelResidue_ = false;

  // Narrower than panelResidue_, and for a different failure: a grayscale pass leaves the
  // controller's RED RAM holding a gray PLANE instead of the previous B/W frame (the SDK tracks
  // the same thing as _redRamSynced). A FAST refresh is a differential update against that RAM,
  // so the next one diffs against a gray plane and the old picture survives underneath the new
  // one. Only a HALF/FULL pass, which drives every pixel to its target, restores a usable
  // baseline. panelResidue_ cannot answer this: any FAST refresh sets it, so it is true almost
  // always and would force a scrub on every image page.
  mutable bool grayPlanesResident_ = false;
  // True while the framebuffer's bytes do not hold what the panel is showing. A build lends those
  // bytes out as inflate scratch (releaseFrameBufferForBuild), so after the loan the e-ink still
  // displays the last page while the buffer behind it holds whatever the inflate left. Anything
  // that composites onto the current frame instead of repainting it has to check this first.
  mutable bool frameBufferContentsStale_ = false;
  // One-shot refresh promotion (see promoteNextRefresh). Mutable because
  // Display entry points are const but must consume the flag.
  mutable bool promotedRefreshPending_ = false;
  mutable HalDisplay::RefreshMode promotedRefresh_ = HalDisplay::FAST_REFRESH;
  // Swap in (and clear) the promoted mode, if one is pending.
  HalDisplay::RefreshMode applyPromotedRefresh(HalDisplay::RefreshMode refreshMode) const;
  // See setFastRefreshCleanup(): 0 = off, and the fast refreshes since the last clean one.
  mutable uint8_t fastCleanupEvery_ = 0;
  mutable uint8_t fastSinceClean_ = 0;
  // Turns every fastCleanupEvery_-th fast refresh in a row into a HALF one.
  HalDisplay::RefreshMode applyFastCleanup(HalDisplay::RefreshMode refreshMode) const;

  // Tiled grayscale strip target. When active, drawPixel()/clearScreen()
  // operate on a caller-owned scratch holding one horizontal band of physical
  // rows [_stripY0, _stripY0 + _stripRows) (panelWidthBytes wide) instead of
  // the shared framebuffer, clipping pixels outside the band. Lets grayscale
  // planes render band-by-band straight to the controller without destroying
  // the BW framebuffer (no storeBwBuffer). Mutable because the render path is
  // const. See beginStripTarget()/endStripTarget().
  mutable uint8_t* _stripBuf = nullptr;
#ifdef BOARD_HAS_PSRAM
  mutable uint8_t* _grayPairMsb = nullptr;
#endif
  mutable int _stripY0 = 0;
  mutable int _stripRows = 0;
  mutable bool _stripActive = false;
#if CROSSPOINT_GRAY_UI
  // Gray frame (see beginGrayFrame): one byte per panel pixel, row-major.
  // GRAY_FOLLOWS_FB means the pixel is whatever the framebuffer says; any
  // other value is its ink, 0 = white .. 15 = black.
  static constexpr uint8_t GRAY_FOLLOWS_FB = 0xFF;
  // Measured overlay levels for anti-aliased edges.
  static constexpr uint8_t GRAY_EDGE_LIGHT_INK = 9;
  static constexpr uint8_t GRAY_EDGE_DARK_INK = 12;
  mutable HalMemory::PsramBuffer grayInk_;
  mutable HalMemory::PsramBuffer grayImage_;  // the packed 16-level image handed to the display
  mutable bool grayFrameActive_ = false;
  mutable bool grayInkCurrent_ = false;     // grayInk_ still matches the framebuffer
  mutable bool grayLevelsApplied_ = false;  // the panel has been given kGrayUiLevels
  // Show the framebuffer and the recorded levels as one 16-level image.
  bool displayGrayFrame(HalDisplay::RefreshMode refreshMode, bool asyncOk = false) const;
  // Compose rows [y0, y1) of grayImage_ across the full line width.
  void composeGrayImageRows(int y0, int y1) const;
  // Ink of panel pixel (px, py) as drawn so far.
  uint8_t grayUnder(int px, int py) const;
  // Blend ink `target` over logical pixel (x, y) at coverage / 256.
  void grayBlend(int x, int y, int target, int coverage) const;
  void recordGlyphInk(const uint8_t* bitmap, int width, int height, const glyphBitmap::Frame& physical, bool twoBit,
                      bool state, int left, int top, int right, int bottom) const;
  void clearGrayRect(int x0, int y0, int x1, int y1) const;
  // Soften the outer edge of a quarter disc of `radius` (and the inner edge of
  // a ring from `innerRadius`, 0 = disc) just drawn in `ink` around (cx, cy).
  void grayArcEdge(int radius, int innerRadius, int cx, int cy, int xDir, int yDir, int ink) const;
#endif
  mutable int clipLeft_ = 0;
  mutable int clipTop_ = 0;
  mutable int clipRight_ = 32767;
  mutable int clipBottom_ = 32767;

  // CJK UI font fallback map: primary (built-in, Latin-only) UI font id -> a
  // size-matched SD-card font id that carries CJK glyphs. When a string drawn
  // or measured with a mapped primary font contains a CJK codepoint the primary
  // cannot render, the whole string is routed to the mapped fallback so it
  // appears at the same point size as the surrounding UI text. Populated by the
  // app-level SD font setup when an SD family is loaded. See resolveTextFontId().
  std::map<int, int> fallbackFontMap_;
  std::map<int, FallbackScale> fallbackScaleMap_;  // primary font id -> scales its fallback draws at
  std::map<int, FaceScale> faceScales_;            // font id -> the scale it is always drawn at
  uint16_t rubyScale_ = 128;                       // see setRubyScale

  // The metrics as the font data holds them, before a FaceScale. The scaled walk applies its own
  // scale to these; the public getters return them scaled.
  int rawFontAscender(int fontId) const;
  int rawFontInkHeight(int fontId) const;
  int rawLineHeight(int fontId) const;
  int rawTextHeight(int fontId) const;
  int rawSpaceWidth(int fontId, EpdFontFamily::Style style, int8_t letterSpacing) const;
  int rawSpaceAdvance(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style,
                      int8_t letterSpacing) const;
  int rawKerning(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style) const;
  bool rawGlyphMetrics(int fontId, uint32_t cp, EpdFontFamily::Style style, int* left, int* width, int* top,
                       int* height) const;
  // Rotated draw: the scaled walk turned through 90 degrees. Clockwise text always takes it.
  void drawTextRotatedScaled(int fontId, int x, int y, const char* text, bool black, EpdFontFamily::Style style,
                             bool clockwise, FaceScale scale) const;

  // If `text` contains a CJK codepoint that `fontId` cannot render and `fontId`
  // has a registered fallback, returns the fallback id; otherwise returns
  // fontId unchanged. The whole string is routed as a unit so each draw/measure
  // call stays single-font (consistent bit depth, metrics, wrapping).
  int resolveTextFontId(int fontId, const char* text, EpdFontFamily::Style style) const;
  // The scales a string redirected from fontId to resolvedFontId is drawn and measured at.
  FallbackScale redirectScale(int fontId, int resolvedFontId) const {
    return resolvedFontId == fontId ? FallbackScale{} : fallbackScaleFor(fontId);
  }
  // One walk for scaled text, drawing it or only measuring it, so the two cannot disagree.
  // scale applies to the font's own glyphs, nonCjkScale to those it takes from its fallback
  // family. shapedText: renderedText may hold shaping tokens (ShapingTokens.h). Returns the pen
  // advance in pixels.
  int layoutTextScaled(int resolvedFontId, int x, int y, const char* renderedText, uint16_t scale, uint16_t nonCjkScale,
                       bool draw, bool black, EpdFontFamily::Style style, int8_t letterSpacing,
                       bool shapedText = false) const;

  // Batch-load `text`'s glyphs into an SD-card font's resident mini tables
  // before a per-glyph measure/draw loop runs. Called when resolveTextFontId
  // redirected a string to the SD fallback: UI screens (file browser, home)
  // draw those strings without the reader's PrewarmScope, and every glyph
  // would otherwise fault through SdCardFont::onGlyphMiss — one .cpfont file
  // open + seek + read per glyph, per redraw, through an 8-slot overflow ring
  // (#2725). One prewarm per string costs a single file open; re-measuring or
  // re-drawing resident glyphs is a RAM-only subset check. No-op for built-in
  // fonts.
  void ensureSdGlyphsResident(int fontId, const char* text, EpdFontFamily::Style style, bool metadataOnly) const;

  void freeBwBufferChunks();
  template <Color color>
  void drawPixelDither(int x, int y) const;
  template <Color color>
  void fillArc(int maxRadius, int cx, int cy, int xDir, int yDir) const;
  // Byte-aligned, orientation-specialized rectangle fill. Rotates the rect's
  // two opposing corners into physical-framebuffer space once, then walks each
  // physical row with head-mask / middle memset / tail-mask byte writes — no
  // per-pixel rotation, no per-pixel RMW.
  template <Color color>
  void fillRectImpl(int x, int y, int width, int height, DitherMode mode = DitherMode::Replace) const;

 public:
  explicit GfxRenderer(HalDisplay& halDisplay)
      : display(halDisplay), renderMode(BW), orientation(Portrait), fadingFix(false) {}
  ~GfxRenderer() {
    releaseSizedVectorFaces(nullptr);
    freeBwBufferChunks();
  }
  // True when `text` in this style is drawn in fontId's registered fallback font instead.
  bool drawsInFallback(const int fontId, const char* text, const EpdFontFamily::Style style) const {
    return resolveTextFontId(fontId, text, style) != fontId;
  }

  // Setup
  void begin();  // must be called right after display.begin()
  void insertFont(int fontId, EpdFontFamily font);
  // Clears both the flash-font map and any SD-font registration for fontId.
  // Coupled to avoid dangling SdCardFont* in sdCardFonts_ when callers free
  // the underlying SdCardFont and forget the SD-side unregister.
  void removeFont(int fontId) {
    fontMap.erase(fontId);
    sdCardFonts_.erase(fontId);
  }

  // Prewarm a string through the SAME resolution drawText uses. Prewarming the requested id
  // warms a font the string will never be drawn with: a CJK title asked for at UI_12 draws
  // from the SD font registered for that size, so warming UI_12 leaves every kanji cold and
  // the render then pulls them one at a time through the on-demand miss handler (~16ms per
  // glyph on device, and the 8-slot overflow ring evicts them again within the same title).
  void prewarmText(int fontId, const char* text, uint8_t styleMask) const;

  void setFontCacheManager(FontCacheManager* m) { fontCacheManager_ = m; }
  FontCacheManager* getFontCacheManager() const { return fontCacheManager_; }
  // Batch-prewarm CJK fallback glyphs for a screenful of static strings in ONE
  // SD pass. List screens redraw every visible row on each repaint; without an
  // up-front batch each row's draw prewarms per-string, and under heap
  // pressure (union merge disabled) each string evicts the previous one — SD
  // reads on every repaint forever. Call once when the screen's strings are
  // known (data load); later measures/draws become RAM-only subset hits.
  // No-op when nothing routes to an SD fallback.
  // The getter form fetches strings one at a time (allocation-free — callers
  // must NOT build a concatenated std::string: its bare-new growth aborts on
  // the heap-tight screens this exists for). A null getter result skips that
  // index.
  using TextGetter = const char* (*)(const void* ctx, uint32_t index);
  void prewarmFallbackText(int fontId, TextGetter getter, const void* ctx, uint32_t textCount,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  bool isFontCacheScanning() const;
  const std::map<int, EpdFontFamily>& getFontMap() const { return fontMap; }
  // Point one registered family's glyph fallback at another. Used to give an SD font loaded
  // for a UI size a SIZE-MATCHED next stop (the built-in family of that size) instead of
  // letting it fall through to the global fallback, which is the reader-size companion.
  void setFamilyFallback(int fontId, const EpdFontFamily* fallback, bool nonCjkFirst = false) {
    const auto it = fontMap.find(fontId);
    if (it != fontMap.end()) it->second.setFallback(fallback, nonCjkFirst);
  }
  void registerSdCardFont(int fontId, SdCardFont* font) { sdCardFonts_[fontId] = font; }

  // The companion/fallback SD font's advance table (nullptr when none). Measurement paths use
  // it to price glyphs the selected font lacks WITHOUT loading their bitmaps from SD -- the
  // on-demand glyphMissHandler path made indexing do a seek+read per missing glyph.
  void setFallbackSdFont(SdCardFont* font) { fallbackSdFont_ = font; }
  SdCardFont* getFallbackSdFont() const { return fallbackSdFont_; }
  const std::map<int, SdCardFont*>& getSdCardFonts() const { return sdCardFonts_; }
  bool isSdCardFont(int fontId) const { return sdCardFonts_.count(fontId) > 0; }
  // TTF (vector) fonts rendered via TtfEpdFont/FreeInkFont. Registered like an
  // ordinary EpdFontFamily (insertFont), plus tracked here so ensureSdCardFontReady()
  // rebuilds their per-page glyph set on demand — the eager analogue of the SD
  // font prewarm. The TtfEpdFont is owned by the caller (SdCardFontSystem).
  void registerTtfFont(int fontId, TtfEpdFont* font) { ttfFonts_[fontId] = font; }
  // Also drops the sized copies made from this font: they borrow its FreeType faces, so owners
  // unregister a font before they free or reload it.
  void unregisterTtfFont(int fontId);
  // The copy of `fontId`'s vector face at `scale` (8.8), or nullptr to draw the scaled bitmap.
  // A side of an EpdGlyph is at most 255 pixels. The default limit keeps every glyph below that;
  // a caller that checks the glyph's size itself can pass a higher one.
  TtfEpdFont* sizedVectorFace(int fontId, uint16_t scale, uint16_t maxPointSize = 96) const;
  const std::map<int, TtfEpdFont*>& getTtfFonts() const { return ttfFonts_; }
  // True when this id is backed by a vector (TTF/OTF) face, whose glyphs are rasterized on
  // demand rather than held in a resident table. Measurement has to resolve those through
  // getGlyph() or it prices them from whatever fallback is resident instead.
  bool isVectorFont(const int fontId) const { return ttfFonts_.find(fontId) != ttfFonts_.end(); }
  // Whether layout measures text in fontId through an SD advance table, its own or that of a .cpfont
  // companion: ensureSdCardFontReady() must then see the text first.
  bool measuresFromSdTable(const int fontId) const {
    return isSdCardFont(fontId) || (fallbackSdFont_ != nullptr && isVectorFont(fontId));
  }
  // Whether fontId's own face covers cp. Fallback fonts are left out: a cached layout is keyed by fontId
  // only, so it must not depend on them. Bitmap and SD fonts answer from coverage tables in RAM.
  bool ownFaceHasCodepoint(int fontId, uint32_t cp, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  // Ruby (furigana) size relative to its base text, 8.8 fixed point; 128 is half (the JLREQ size).
  // The reader sets it from its render spec, which keys the section caches on it, so layout and
  // drawing read the same value.
  void setRubyScale(const uint16_t scale) { rubyScale_ = scale; }
  uint16_t rubyScale() const { return rubyScale_; }
  // Register/clear size-matched CJK UI fallbacks (see fallbackFontMap_).
  // setFallbackFont maps a primary UI font id to an SD font id of the same size.
  // scale (8.8 fixed point, 256 = as is): draw the fallback's glyphs that much smaller or larger,
  // for a fallback that is not the primary's size -- the CJK cuts start at 12 pt, the UI fonts at 8.
  // nonCjkScale: the same for what the fallback itself takes from ITS fallback family (the
  // built-in Latin of a CJK companion, see EpdFontFamily::setFallback), which has its own size.
  void setFallbackFont(int primaryFontId, int fallbackFontId, uint16_t scale = 256, uint16_t nonCjkScale = 256) {
    fallbackFontMap_[primaryFontId] = fallbackFontId;
    if (scale == 256 && nonCjkScale == 256) {
      fallbackScaleMap_.erase(primaryFontId);
    } else {
      fallbackScaleMap_[primaryFontId] = {scale, nonCjkScale};
    }
  }
  // Draw and measure fontId at a fixed scale from now on (see FaceScale).
  void setFaceScale(int fontId, uint16_t own, uint16_t fallback, bool sizeFallbacks = false, bool matchOwnEm = false) {
    const FaceScale face{own, fallback, sizeFallbacks, matchOwnEm};
    if (face.identity()) {
      faceScales_.erase(fontId);
    } else {
      faceScales_[fontId] = face;
    }
  }
  FaceScale faceScaleFor(int fontId) const {
    const auto it = faceScales_.find(fontId);
    return it == faceScales_.end() ? FaceScale{} : it->second;
  }
  void clearFallbackFont(int primaryFontId) {
    fallbackFontMap_.erase(primaryFontId);
    fallbackScaleMap_.erase(primaryFontId);
  }
  FallbackScale fallbackScaleFor(int primaryFontId) const {
    const auto it = fallbackScaleMap_.find(primaryFontId);
    return it == fallbackScaleMap_.end() ? FallbackScale{} : it->second;
  }

  // Ensure SD card font glyph data is loaded for the given text. Called from layout code
  // (which holds a const GfxRenderer&) before measuring word widths. Safe to call on non-SD fonts (no-op).
  // styleMask: bitmask of styles to prepare (bit 0=regular, 1=bold, 2=italic, 3=bold-italic).
  void ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F) const;
  // False when `fontId` is an SD font whose advance table was released.
  bool sdAdvancesReady(int fontId) const;
  // Packed variant for the paragraph layout path: each segment holds
  // consecutive NUL-terminated words (WordStore chunks), so a whole paragraph
  // is scanned without materializing per-word strings.
  void ensureSdCardFontReady(int fontId, const char* const* segments, const size_t* segmentLens, size_t segmentCount,
                             bool includeSpace, bool includeHyphen, uint8_t styleMask = 0x0F) const;

  // Orientation control (affects logical width/height and coordinate transforms)
  void setOrientation(const Orientation o) { orientation = o; }
  Orientation getOrientation() const { return orientation; }

  // Fading fix control
  void setFadingFix(const bool enabled) { fadingFix = enabled; }

  // Screen ops
  int getScreenWidth() const;
  int getScreenHeight() const;
  // Always returns logical UI units, independent of the render task's PhysicalScope.
  void tapToLogical(float nx, float ny, int& outX, int& outY) const;
  // The inverse: a logical point as a normalized touch position in the panel's native frame.
  void logicalToTap(int x, int y, float& nx, float& ny) const;
  void displayBuffer(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  // True when the panel may carry refresh residue (FAST turns, grayscale plane
  // writes) that a static screen -- the sleep image -- would freeze in place.
  // Cleared by any HALF or FULL pass. See panelResidue_.
  [[nodiscard]] bool panelHasResidue() const { return panelResidue_; }
  // True while the controller's RED RAM still holds a grayscale plane rather than a B/W
  // baseline, so a FAST (differential) refresh would diff against it. Callers that are about to
  // put a fresh full-screen image up must take a HALF pass instead. See grayPlanesResident_.
  [[nodiscard]] bool panelHasGrayPlanes() const { return grayPlanesResident_; }
  // One-shot: the next displayBuffer(), displayBufferAsync(), or
  // displayGrayscaleBase() call uses `mode`
  // instead of what its caller asked for, then the override clears itself.
  // Lets a closing overlay (the control center's refresh tile) hand a
  // ghost-cleanup waveform to the repaint of whatever screen is underneath,
  // which it cannot reach directly.
  void promoteNextRefresh(const HalDisplay::RefreshMode mode) const {
    promotedRefreshPending_ = true;
    promotedRefresh_ = mode;
  }
  // Every `every`-th fast refresh in a row runs as HALF, clearing what fast passes leave behind on a
  // panel whose fast waveform ghosts. 0 turns it off. Set per screen by ActivityManager.
  void setFastRefreshCleanup(const uint8_t every) const { fastCleanupEvery_ = every; }
  // For a caller whose waveform is not a displayBuffer() (a deferred grayscale base): whether a
  // promotion is waiting, and taking it -- `mode` when none is.
  [[nodiscard]] bool refreshPromotionPending() const { return promotedRefreshPending_; }
  HalDisplay::RefreshMode takePromotedRefresh(const HalDisplay::RefreshMode mode) const {
    return applyPromotedRefresh(mode);
  }
  // Non-blocking refresh: starts the waveform and returns so CPU work (e.g.
  // grayscale strip rendering) can overlap the panel's refresh time. The
  // framebuffer must stay untouched until waitRefreshComplete(). Falls back to
  // a blocking refresh when fadingFix is enabled or the panel lacks deferral
  // support. See HalDisplay::displayBufferAsync for the baseline contract.
  void displayBufferAsync(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  void waitRefreshComplete() const;
  // True when displayBufferAsync() genuinely overlaps: panel defers and
  // fadingFix isn't forcing the blocking path. Callers can skip overlap
  // scaffolding (e.g. whole-plane grayscale buffers) when false.
  bool supportsAsyncRefresh() const;
  // When checking stripUploads, pass the grayscale mode used for the planes.
  HalDisplay::GrayscaleCapabilities grayscaleCapabilities(
      HalDisplay::GrayscaleMode mode = HalDisplay::GrayscaleMode::Overlay) const;
  // Only pixels inside this screen rectangle may have changed since the last display.
  void displayWindow(int x, int y, int width, int height) const;
  // Repaint a B/W rectangle over retained gray pixels; false means the caller must use its normal paint.
  bool displayRetainedGrayscaleOverlay(int x, int y, int width, int height, bool restore = false) const;
  void invertScreen() const;
  void clearScreen(uint8_t color = 0xFF) const;
  void getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const;

  // Tiled grayscale strip target. While active, drawPixel() and clearScreen()
  // operate on `scratch` (panelWidthBytes * stripRows bytes, holding physical
  // rows [stripY0, stripY0 + stripRows)) instead of the framebuffer; pixels
  // whose physical row falls outside the band are clipped. The clip is applied
  // after the orientation rotate, so it is orientation-agnostic. Used to render
  // grayscale planes band-by-band without a full second buffer.
  void beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const;
#ifdef BOARD_HAS_PSRAM
  // Caller owns both equally sized targets until endStripTarget(). Supports text and
  // DirectPixelWriter images; drawBitmap and other image paths write the LSB plane only.
  void beginGrayPairTarget(uint8_t* lsb, uint8_t* msb, int rows) const;
  uint8_t* getGrayPairMsb() const { return _grayPairMsb; }
  // While a gray pair is the target: marks a light gray pixel, which the LSB plane leaves alone.
  void markMsbPlaneOnly(int x, int y) const;
#endif
  void endStripTarget() const;

  // Band culling for tiled grayscale. Takes a glyph bounding box in logical
  // screen coords and returns false only when a strip is active AND the box's
  // physical y-extent lies entirely outside the active band, letting callers
  // skip an expensive bitmap decode. Returns true when no strip is active.
  // Corners are rotated to physical, so it is orientation-aware.
  bool glyphIntersectsStrip(int x0, int y0, int x1, int y1) const;

  // Active pixel-write target for raw writers (DirectPixelWriter) that bypass
  // drawPixel for speed. When a strip target is active these return the band
  // scratch plus its physical-row origin and extent; otherwise the full
  // framebuffer ([0, panelHeight)). Writers subtract the origin and clip to the
  // extent, so they honor tiled-grayscale banding without per-pixel method calls.
  uint8_t* getWriteTarget() const { return _stripActive ? _stripBuf : frameBuffer; }
  int getWriteOriginY() const { return _stripActive ? _stripY0 : 0; }
  int getWriteRows() const { return _stripActive ? _stripRows : panelHeight; }

  // Drawing
  // UI drawing clip in logical coordinates; independent of panel orientation.
  std::array<int, 4> getClipRect() const {
    if (uiScaleActive_) {
      return {lp(clipLeft_), lp(clipTop_), lp(clipRight_ - clipLeft_), lp(clipBottom_ - clipTop_)};
    }
    return {clipLeft_, clipTop_, clipRight_ - clipLeft_, clipBottom_ - clipTop_};
  }
  void setClipRect(int x, int y, int width, int height) const {
    if (uiScaleActive_) spRect(x, y, width, height);
    clipLeft_ = x;
    clipTop_ = y;
    clipRight_ = x + width;
    clipBottom_ = y + height;
  }
  void drawPixel(int x, int y, bool state = true) const;
  // Whether the pixel at logical (x, y) is ink in the BW framebuffer. False off-panel and while a
  // grayscale strip is being rendered, which has no whole frame to read back.
  bool readPixel(int x, int y) const;
  // Draw glyph ink with clipping and orientation resolved once per glyph.
  void drawGlyphBitmap(const uint8_t* bitmap, int width, int height, const glyphBitmap::Frame& frame, bool twoBit,
                       RenderMode mode, bool state) const;
  void drawLine(int x1, int y1, int x2, int y2, bool state = true) const;
  void drawLine(int x1, int y1, int x2, int y2, int lineWidth, bool state) const;
  void drawArc(int maxRadius, int cx, int cy, int xDir, int yDir, int lineWidth, bool state) const;
  void drawRect(int x, int y, int width, int height, bool state = true) const;
  void drawRect(int x, int y, int width, int height, int lineWidth, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool roundTopLeft,
                       bool roundTopRight, bool roundBottomLeft, bool roundBottomRight, bool state) const;
  void maskRoundedRectOutsideCorners(int x, int y, int width, int height, int radius, Color color = Color::White) const;
  void fillRect(int x, int y, int width, int height, bool state = true) const;
  // XOR-invert exactly the given logical rectangle, leaving what is under it legible in reverse
  // video. Self-inverse: inverting the same rectangle a second time restores the original pixels
  // bit for bit, so a moving selection cursor needs no saved copy of what it covered and no
  // re-render of the content beneath it. Edge-exact (head/tail bit masks), unlike the 8px-aligned
  // readFramebufferRegion/writeFramebufferRegion pair.
  void invertRect(int x, int y, int width, int height) const;
  // PreserveInk adds the pattern's black pixels without clearing existing ink.
  void fillRectDither(int x, int y, int width, int height, Color color, DitherMode mode = DitherMode::Replace) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, Color color) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, bool roundTopLeft, bool roundTopRight,
                       bool roundBottomLeft, bool roundBottomRight, Color color) const;
  void drawImage(const uint8_t bitmap[], int x, int y, int width, int height) const;
  void drawIcon(const uint8_t bitmap[], int x, int y, int size) const;
#if CROSSPOINT_HIRES_UI_ICONS
  // Under a UI scale, drawIcon and drawMask draw an icon's hi-res artwork when
  // the table has it. The table must outlive the renderer.
  void setHiResIcons(const HiResIcon* icons, size_t count) {
    hiResIcons_ = icons;
    hiResIconCount_ = count;
  }
#endif
#if CROSSPOINT_GRAY_UI
  // Draw a 1-bit mask (row-major, MSB first, natural orientation) scaled to
  // width x height at (x, y). `inkIsZero` says which bit value is ink; black
  // false draws the ink white. Scaling is bilinear, so curves and diagonals
  // stay even at the board's UI scale.
  void drawMask(const uint8_t* bits, int srcWidth, int srcHeight, bool inkIsZero, int x, int y, int width, int height,
                bool black = true) const;
#endif
  // Board UI scale (BoardProfile::uiScale). While active, every public draw
  // and measure call takes and returns logical coordinates, multiplied by the
  // scale on the way to the panel; glyphs, icons and bitmaps are drawn at
  // physical resolution. 1.0 (every board but the dense ones) is the identity.
  static float uiScale() { return uiScale_; }
  // Converts a rect in the caller's units to physical pixels (unchanged when
  // no UI scale is active).
  // A scaled board changes uiScaleActive_ at run time.
  // cppcheck-suppress functionStatic
  void physicalRect(int& x, int& y, int& width, int& height) const {
    if (uiScaleActive_) spRect(x, y, width, height);
  }
  // While alive, this task's drawing calls take and return physical pixels. Scaled public
  // calls use it so their implementation is not scaled again; callers use it
  // for content that already is panel pixels: book images, XTC pages, sleep
  // and BMP images.
  struct PhysicalScope {
#if CROSSPOINT_UI_SCALE
    const bool previous = uiScaleActive_;
    explicit PhysicalScope(const GfxRenderer&) { uiScaleActive_ = false; }
    ~PhysicalScope() { uiScaleActive_ = previous; }
#else
    explicit PhysicalScope(const GfxRenderer&) {}
#endif
  };
  // A bitmap's size in the caller's units: its pixels are physical, so under
  // UI scale it covers fewer logical units.
  // A scaled board changes uiScaleActive_ at run time.
  // cppcheck-suppress functionStatic
  int bitmapWidth(const Bitmap& bitmap) const { return uiScaleActive_ ? lp(bitmap.getWidth()) : bitmap.getWidth(); }
  // cppcheck-suppress functionStatic
  int bitmapHeight(const Bitmap& bitmap) const { return uiScaleActive_ ? lp(bitmap.getHeight()) : bitmap.getHeight(); }
  // allowUpscale: by default the image only shrinks to fit maxWidth x maxHeight (covers and sleep
  // screens rely on this); pass true to also grow a source smaller than the box up to fill it
  // (manga panel zoom). Only wired through the 1-bit path -- the grayscale path always shrink-fits.
  // ditherGrays: in BW mode, draw the two gray levels as a 2x2 ordered dither instead of solid
  // black, for a picture that gets no grayscale passes afterwards.
  bool drawBitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0, float cropY = 0,
                  bool allowUpscale = false, bool whiteAsTransparent = false, bool ditherGrays = false) const;
  bool drawBitmap1Bit(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, bool allowUpscale = false) const;
  // Counter-invert content images in the logical framebuffer so output-level
  // dark mode leaves their original polarity unchanged.
  void preserveImagePolarity(int x, int y, int width, int height) const;
  void fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state = true) const;

  // Snapshot / restore a screen-coordinate framebuffer region (byte-aligned in
  // panel memory). readFramebufferRegion returns the bytes written to dst, or
  // 0 when the region is empty, offscreen, or exceeds dstCapacity. Pass the
  // same rectangle to writeFramebufferRegion to restore the saved pixels.
  // Enables partial-repaint patterns (e.g. moving a selection highlight)
  // without re-rendering the whole page.
  size_t readFramebufferRegion(int x, int y, int w, int h, uint8_t* dst, size_t dstCapacity) const;
  void writeFramebufferRegion(int x, int y, int w, int h, const uint8_t* src);

  // Text
  // Layout may use advance-only SD font tables; rendered measurement includes kerning and ligatures.
  enum class TextMeasureMode { Layout, Rendered };
  int getTextWidth(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                   BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t letterSpacing = 0) const;
  int getTextWidthScaled(int fontId, const char* text, uint16_t scale,
                         EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                         BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t letterSpacing = 0) const;
  void drawCenteredText(int fontId, int y, const char* text, bool black = true,
                        EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                        BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO) const;
  void drawText(int fontId, int x, int y, const char* text, bool black = true,
                EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t letterSpacing = 0) const;

  // A word as layout measured it: `text` is its logical form, which picks the
  // font as for any string, and `display` the form resolveForDisplay() made
  // of it, or nullptr when it made none. The overloads taking one draw and
  // measure a display form without shaping again, so a page turn draws what
  // layout measured; without one they resolve `text` like any string.
  struct LaidOutText {
    const char* text;
    const char* display;
  };
  void drawText(int fontId, int x, int y, const LaidOutText& text, bool black = true,
                EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const;
  void drawTextScaled(int fontId, int x, int y, const char* text, uint16_t scale, bool black = true,
                      EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t letterSpacing = 0) const;
  int getSpaceWidth(int fontId, EpdFontFamily::Style style = EpdFontFamily::REGULAR, int8_t letterSpacing = 0) const;
  /// Returns the total inter-word advance: fp4::toPixel(spaceAdvance + kern(leftCp,' ') + kern(' ',rightCp)).
  /// Using a single snap avoids the +/-1 px rounding error that arises when space advance and kern are
  /// snapped separately and then added as integers.
  int getSpaceAdvance(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style,
                      int8_t letterSpacing = 0) const;
  /// Returns the kerning adjustment between two adjacent codepoints. Letter spacing is not part of it:
  /// a word's width already holds the spacing after its last letter.
  int getKerning(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style) const;
  /// mode Layout measures as line breaking reserves; Rendered resolves glyphs exactly as the draw
  /// loops do, so a reservation matches drawn ink (see getRenderAdvanceX).
  int getTextAdvanceX(int fontId, const char* text, EpdFontFamily::Style style, int8_t letterSpacing = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const;
  // Render-truth advance for SHORT strings: resolves glyphs exactly as the draw loops do
  // (on-demand SD load), so layout reservations match drawn ink. See implementation note.
  int getRenderAdvanceX(int fontId, const char* text, EpdFontFamily::Style style) const;
  bool getGlyphMetrics(int fontId, uint32_t cp, EpdFontFamily::Style style, int* left, int* width, int* top,
                       int* height) const;
  // True when the font lacks this block or square (syntheticGlyph::isSolid) and draws it as a
  // synthetic box sized from its ascender.
  bool drawsSyntheticSolid(int fontId, uint32_t cp, EpdFontFamily::Style style) const;
  int getTextAdvanceX(int fontId, const LaidOutText& text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const;

  // The form getTextAdvanceX measures a complex-script `text` in: shaped
  // glyph tokens (ShapingTokens.h), or reordered vowel signs when the font
  // cannot shape. A font that shapes but could not shape `text` just now
  // (e.g. memory ran short) gets the unshaped form, so the page draws the width
  // layout measured. Returns false, leaving `out` untouched, when `text`
  // draws as it is: a font that cannot shape needs no reordering, or the font
  // does not draw the script. Tied to this font and style; layout stores it
  // in the page cache as a LaidOutText display form.
  bool resolveForDisplay(int fontId, const char* text, EpdFontFamily::Style style, std::string& out) const;

  // While one of these is alive, repeated runs shape once (see
  // ComplexShaper::beginMemo). Scope it to a paragraph's layout.
  class ShapingMemoScope {
    const bool enabled;

   public:
    explicit ShapingMemoScope(bool enabled = true);
    ~ShapingMemoScope();
    ShapingMemoScope(const ShapingMemoScope&) = delete;
    ShapingMemoScope& operator=(const ShapingMemoScope&) = delete;
  };

 private:
  // drawText and getTextAdvanceX once `text` is the visual stream (bidi
  // resolved, complex scripts shaped) and `resolvedFontId` the font it draws in.
  // `shapedText`: `text` may hold shaping tokens; other text skips token handling.
  void drawVisualText(int fontId, int resolvedFontId, int x, int y, const char* text, bool shapedText, bool black,
                      EpdFontFamily::Style style, int8_t tracking) const;
  // Advance (12.4) of a glyph the font's own table has none for, from the font that draws it; 0 when unknown.
  int32_t borrowedAdvance(const EpdFontFamily& font, uint32_t cp, EpdFontFamily::Style style) const;
  int measureVisualText(int resolvedFontId, const char* text, bool shapedText, EpdFontFamily::Style style,
                        int8_t tracking, TextMeasureMode mode) const;

 public:
  int getFontAscenderSize(int fontId) const;
  // Vertical extent the glyphs actually occupy: ascender above the baseline plus descender below.
  // Distinct from getLineHeight(), which is the font's newline advance -- several of the built-in
  // faces set that SMALLER than their own ink, so a line advance taken from it alone lets a
  // descender on one line run into an ascender on the next.
  int getFontInkHeight(int fontId) const;
  // The y drawText() will put `text`'s baseline at, given the same `y`. Text containing CJK is
  // routed to a registered SD fallback whose metrics differ from fontId's, and drawText adds a
  // line-height correction on top -- so a caller that has to place something on the SAME line as
  // drawn text (vertical-text ruby aligning a rotated mark with its upright neighbours) cannot
  // get there from getFontAscenderSize(fontId) alone.
  int textBaselineOffset(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  int getLineHeight(int fontId) const;
  int getLineHeightScaled(int fontId, uint16_t scale) const;
  // Explicit line spacing scales font size; the one-argument form returns font metrics.
  int getLineHeight(int fontId, float compression) const;
  std::string truncatedText(int fontId, const char* text, int maxWidth,
                            EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Word-wrap \p text into at most \p maxLines lines, each no wider than
  /// \p maxWidth pixels. Overflowing words and excess lines are UTF-8-safely
  /// truncated with an ellipsis (U+2026).
  std::vector<std::string> wrappedText(int fontId, const char* text, int maxWidth, int maxLines,
                                       EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;

  // Text turned 90 degrees clockwise, for short labels such as the side button hints. It leaves combining marks
  // out, does not shape complex scripts, and does not batch-load SD glyphs: each missing one is a card read.
  void drawTextRotated90CW(int fontId, int x, int y, const char* text, bool black = true,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  void drawTextRotated90CCW(int fontId, int x, int y, const char* text, bool black = true,
                            EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  // drawTextRotated90CCW at a scale (8.8 fixed point, 256 = as is), for text set at a CSS font-size.
  void drawTextRotated90CCWScaled(int fontId, int x, int y, const char* text, uint16_t scale, bool black = true,
                                  EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  // Renders one codepoint magnified by an integer factor, its INK box placed at
  // (inkLeftX, inkTopY): the glyph bitmap's top-left lands exactly there, and the glyph's own
  // left/top bearings are deliberately NOT added. The caller is positioning the visible mark
  // directly, so a caller that wants the glyph on a baseline applies the bearings itself (see
  // ParsedText::prepareDropCap, which derives inkTop from the ascender and the top bearing) --
  // adding them here as well would shift every drop cap by its own bearing twice.
  //
  // A vector font's letter is rasterized at the enlarged size. Other fonts only have the bitmap,
  // which is magnified with its edges smoothed (scaledGlyph::magnifiedLevel).
  //
  // Reports the ink box reserved for the glyph (bitmap size x scale); drawing is
  // skipped and false returned when the font or the glyph is missing.
  bool drawCharUpscaled(int fontId, uint32_t cp, int scale, int inkLeftX, int inkTopY, bool black = true,
                        EpdFontFamily::Style style = EpdFontFamily::REGULAR, int* inkWidthOut = nullptr,
                        int* inkHeightOut = nullptr) const;

  // Renders a single codepoint rotated 90° CCW and positioned inside a vertical
  // cell. shiftType is from Kinsoku::verticalShiftType():
  // 0=no bias, 2=closing bracket, 3=opening bracket, 4=dash/choonpu.
  // Reports where drawCharVerticalRotatedInCell() would put this glyph's ink (top y and
  // height, in cellTopY's coordinate space) without drawing. Vertical layout uses it so a
  // rotated Latin run keeps clear of the brackets it sits between.
  bool verticalPunctInkBox(int fontId, uint32_t cp, EpdFontFamily::Style style, int cellTopY, int cellSize,
                           int shiftType, int* inkTop, int* inkHeight, uint16_t scale = 256) const;
  // `scale` (8.8 fixed point, 256 = as is) draws the glyph that much larger or smaller, for text set
  // at a CSS font-size; cellSize is the cell at that size.
  void drawCharVerticalRotatedInCell(int fontId, int cellLeftX, int cellTopY, int cellSize, uint32_t cp, int shiftType,
                                     bool black = true, EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                                     int* inkTopOut = nullptr, int* inkHeightOut = nullptr, uint16_t scale = 256) const;
  int getTextHeight(int fontId) const;

#if CROSSPOINT_GRAY_UI
  // Gray frame: between begin and end, drawing goes to the framebuffer as
  // usual. The extra plane records gray edges for text, icons and corners.
  // begin returns false when the panel takes no 16-level image or the buffers
  // cannot be allocated. A frame drawn over the last gray one, without
  // clearScreen(), keeps the levels of what it does not redraw.
  bool beginGrayFrame() const;
  void endGrayFrame() const { grayFrameActive_ = false; }
  bool grayFrameActive() const { return grayFrameActive_; }
  // Show a still picture in the panel's 16 levels, placed as drawBitmap()
  // places it, in one clean frame of the panel's own table (smooth levels; a
  // still does not mind that they pass through black). The levels come from
  // the bitmap itself when it has 8 or more bits per pixel, else from the
  // 8-bit gray copy stored after it. False, with nothing shown, when there is
  // neither or the panel takes no 16-level image; the bitmap's read position
  // is then undefined (rewindToData() before drawing it another way).
  bool displayGray16Bitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0,
                           float cropY = 0) const;
#else
  static constexpr bool grayFrameActive() { return false; }
#endif

  // Grayscale functions
  void setRenderMode(RenderMode mode);
  RenderMode getRenderMode() const { return renderMode; }
  // Settle the full frame after displaying the B/W base and before writing
  // the grayscale planes (no-op on X4).
  void preconditionGrayscale() const;
  // Display the framebuffer as the base frame for a grayscale overlay that
  // follows (X3: OEM differential base waveform; others: plain display with
  // `fallback`).
  void displayGrayscaleBase(HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH) const;
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode mode,
                            HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH) const;
  void copyGrayscaleLsbBuffers() const;
  void copyGrayscaleMsbBuffers() const;
  void displayGrayBuffer() const;
  // The two gray passes after the B/W base: for the LSB and then the MSB plane, clear the
  // framebuffer to `clearByte` (kGrayPlaneNoClear: `draw` prepares it), set the plane's render
  // mode, call `draw`, and upload the plane; then show both. Ends in BW mode. False, with nothing
  // shown, when `draw` fails for a plane.
  static constexpr int kGrayPlaneNoClear = -1;
  bool drawGrayPlanes(bool (*draw)(void* ctx, RenderMode plane), void* ctx, int clearByte);
  template <typename Draw>
  bool drawGrayPlanes(Draw& draw, const int clearByte) {
    return drawGrayPlanes([](void* ctx, const RenderMode plane) { return (*static_cast<Draw*>(ctx))(plane); }, &draw,
                          clearByte);
  }
  // Active input encoding, used when drawing monochrome overlays into planes.
  bool grayPlanesAreAbsolute() const { return absoluteGrayPlanes; }
  // B/W pass: draw 2-bit image pixels as a 2x2 ordered dither instead of
  // "any ink is black". Only for pages that get no image grayscale pass,
  // because overlay gray planes expect every gray pixel black in the base.
  void setDitherImagesInBw(bool enabled) { ditherImagesInBw = enabled; }
  bool imagesDitheredInBw() const { return ditherImagesInBw; }

  // Tiled grayscale (X4): stream one band of a plane straight to controller RAM
  // from `scratch` (panelWidthBytes * numRows, physical rows [yStart, yStart+
  // numRows)), bypassing the framebuffer. Check grayscaleCapabilities(mode).stripUploads
  // with the same grayscale mode used for the planes.
  void writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const;
  bool supportsStripGrayscale() const;
  // Returns true if the buffer was stored. `headroom` is free heap that must remain after the copy:
  // an optional snapshot (the reader toolbar) asks for more, so it never starves the next render.
  bool storeBwBuffer(size_t headroom = 4096);
  // Restore and free the stored buffer. resyncPanelBaseline rewrites the
  // controller's differential baseline to the restored frame — correct after
  // a grayscale render (the glass matches the stored BW plane), WRONG when
  // the glass shows content painted after the store (overlay chrome): the
  // next differential would treat that content as already erased and leave
  // it on the glass. Such callers pass false so the baseline keeps tracking
  // what was last pushed.
  void restoreBwBuffer(bool resyncPanelBaseline = true);
  // Free a stored buffer without restoring it (the page under it changed).
  void discardStoredBwBuffer() { freeBwBufferChunks(); }
  void cleanupGrayscaleWithFrameBuffer() const;

  // Font helpers
  const uint8_t* getGlyphBitmap(const GlyphBitmapSource& source, const EpdGlyph* glyph) const;

  // Lend the 48 KB framebuffer's bytes to a memory-hungry phase (chapter
  // builds) WITHOUT freeing the allocation, so it never moves and repeated
  // loans cannot fragment the heap. Between release and restore NOTHING may
  // draw or display — the panel keeps showing its last refreshed image. The
  // lent bytes are published via buildscratch::claim() for consumers like
  // InflateStream. restore returns the buffer white, so the caller must
  // redraw the full screen; it cannot fail (no allocation involved).
  void releaseFrameBufferForBuild();
  bool restoreFrameBufferAfterBuild();
  bool hasFrameBuffer() const { return frameBuffer != nullptr; }
  // Whether the framebuffer's CONTENTS can be trusted -- hasFrameBuffer() only answers for the
  // pointer, which comes back intact after a build loan even though the pixels did not.
  bool frameBufferContentsStale() const { return frameBufferContentsStale_; }
  // The caller put the pre-loan bytes back after a loan (e.g. from an SD copy).
  void markFrameBufferContentsRestored() { frameBufferContentsStale_ = false; }
  // Bumped by every loan. A loan returns the buffer white, so a caller that ran code which may lend
  // (e.g. a background chapter-build step) compares this to know the page it drew is gone.
  uint32_t frameBufferLoanCount() const { return frameBufferLoans; }

  // RAII form of the loan above, for blocking build regions with early-return
  // error paths: restores on scope exit (or explicitly via end()). Display the
  // popup/screen the panel should hold BEFORE constructing one. Constructing
  // while the framebuffer is already lent yields an inert loan (nesting-safe).
  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer& renderer);
    ~FrameBufferLoan() { end(); }
    void end();
    FrameBufferLoan(const FrameBufferLoan&) = delete;
    FrameBufferLoan& operator=(const FrameBufferLoan&) = delete;

   private:
    GfxRenderer& renderer_;
    bool active_ = false;
  };

  // Low level functions
  uint8_t* getFrameBuffer() const;
  size_t getBufferSize() const;
  uint16_t getDisplayWidth() const { return panelWidth; }
  uint16_t getDisplayHeight() const { return panelHeight; }
  uint16_t getDisplayWidthBytes() const { return panelWidthBytes; }

  // Region cache: take a logical (orientation-aware) rect, hit the framebuffer
  // bytes that the rect can have touched, and pump them in or out of a caller-
  // supplied buffer. Used by HomeActivity to snapshot just the cover tile
  // (~16 KB in Portrait) instead of cloning the entire 48 KB framebuffer.
  //
  // getRegionByteSize: required buffer length for the rect at current orientation.
  // copyRegionToBuffer / copyBufferToRegion: false if `bufSize` is smaller than that.
  size_t getRegionByteSize(int logicalX, int logicalY, int logicalW, int logicalH) const;
  bool copyRegionToBuffer(int logicalX, int logicalY, int logicalW, int logicalH, uint8_t* buf, size_t bufSize) const;
  bool copyBufferToRegion(int logicalX, int logicalY, int logicalW, int logicalH, const uint8_t* buf,
                          size_t bufSize) const;
};
