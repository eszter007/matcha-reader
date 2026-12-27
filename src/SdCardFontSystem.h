#pragma once

#include <HalStorage.h>  // HalFile (kept open for streamed TTFs)
#ifdef BOARD_HAS_PSRAM
#include <HalMemory.h>
#include <StreamBlockCache.h>
#endif
#include <SdCardFontManager.h>
#include <SdCardFontRegistry.h>
#include <VectorFontSupport.h>

#include "util/CjkScript.h"

#if CROSSPOINT_VECTOR_FONTS
#include <FontPsram.h>  // PsramVector for resident TTF bytes
#endif

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class EpdFontFamily;
class GfxRenderer;
class EpdFontFamily;
class TtfEpdFont;

/// Facade that owns the SD card font registry, manager, and resolver logic.
/// Hides implementation details behind a single begin() + ensureLoaded() API.
class SdCardFontSystem {
 public:
  // Constructor and destructor are out-of-line (defined in the .cpp where
  // TtfEpdFont is a complete type) so the std::unique_ptr<TtfEpdFont> member
  // can be constructed/destroyed with only a forward declaration visible here.
  SdCardFontSystem();
  ~SdCardFontSystem();
  SdCardFontSystem(const SdCardFontSystem&) = delete;
  SdCardFontSystem& operator=(const SdCardFontSystem&) = delete;
  /// Discover SD card fonts and load user's saved selection. Call once during setup.
  void begin(GfxRenderer& renderer, const EpdFontFamily& small, const EpdFontFamily& ui10, const EpdFontFamily& ui12);

  /// Ensure the correct SD font family is loaded for the current settings.
  /// Call before entering the reader or after settings change.
  /// The caller holds RenderLock after startup.
  /// Also re-discovers if the registry has been marked dirty (e.g. by web upload).
  /// Settings previews can defer retries so the displayed family list stays stable.
  void ensureLoaded(GfxRenderer& renderer, bool retryUnavailable = true);

  static bool supportsUiFont(const SdCardFontFamilyInfo& family);

  /// Bind the UI font to an installed family or the built-ins (empty name).
  /// Returns false on failure, with the built-ins restored. The caller holds
  /// RenderLock after startup.
  bool applyUiFont(GfxRenderer& renderer, const char* name);
  const char* activeUiFontName() const;
#if CROSSPOINT_VECTOR_FONTS
  bool uiTtfFailed() const { return uiTtfFailed_.load(std::memory_order_relaxed); }
  void recoverUiFont(GfxRenderer& renderer);
#endif

  /// Release SD font handles and restore built-ins before storage leaves firmware control.
  /// The caller holds RenderLock.
  void releaseForStorage(GfxRenderer& renderer);

  /// Load what a release unloaded: the reader's fonts and the UI font. For a device that goes on
  /// after a Wi-Fi session without a restart (wifistart::reloadFonts()). The caller holds RenderLock.
  void restoreAfterRelease(GfxRenderer& renderer);

  /// The font ID of the resident reader font: the selected family, or what stands in for it
  /// (ensureSelectedLoaded()). The arguments are the saved selection, which that already resolved.
  /// Returns 0 when nothing is resident. Used by CrossPointSettings::getReaderFontId().
  int resolveFontId(const char* familyName, uint8_t pointSize) const;

  /// Declare which CJK script the current reading context needs rendered properly (a Japanese
  /// or Chinese EPUB, forced vertical text, manga), or None. The companion font is only loaded
  /// while needed -- opening a non-CJK book must not pay the SD font load or hold its tables in
  /// RAM. Applies immediately (loads/unloads the fallback and recomputes the global fallback).
  void setCjkFallbackNeeded(GfxRenderer& renderer, CjkScript script);

  /// Home and the library lists: load the CJK companion for the UI alone, because a title on
  /// screen uses characters the built-in CJK subset lacks (Chinese titles, rare kanji). The
  /// companion's UI sizes then serve the list rows. Cleared by the next setCjkFallbackNeeded():
  /// once a book is open, the book decides. None releases a companion only the UI wanted.
  void setUiCjkNeeded(GfxRenderer& renderer, CjkScript script);
  /// Tries once more to load the companion of setUiCjkNeeded() if it did not load then. True when it is loaded now.
  bool retryUiCjk(GfxRenderer& renderer);
  /// The script of the last setUiCjkNeeded(), None once a book or releaseAllResidentFonts() ended it.
  CjkScript uiCjkNeeded() const { return uiCjkScript_; }
  /// setUiCjkNeeded() for a list screen: the first listed title the built-in subset cannot draw
  /// decides, a Latin-only list releases a companion only the UI wanted. titleOf(item) gives the
  /// UTF-8 text of one item.
  template <typename Range, typename TitleOf>
  void setUiCjkNeededForTitles(GfxRenderer& renderer, const Range& items, TitleOf titleOf) {
    CjkScript script = CjkScript::None;
    for (const auto& item : items) {
      script = uiCjkScriptFor(titleOf(item));
      if (script != CjkScript::None) break;
    }
    setUiCjkNeeded(renderer, script);
  }
  /// The same for book lists, whose rows also show the author: a rare kanji in a name
  /// (澤村御影) needs the companion even when every title fits the built-in subset.
  template <typename Range, typename TitleOf, typename AuthorOf>
  void setUiCjkNeededForBooks(GfxRenderer& renderer, const Range& items, TitleOf titleOf, AuthorOf authorOf) {
    CjkScript script = CjkScript::None;
    for (const auto& item : items) {
      script = uiCjkScriptFor(titleOf(item));
      if (script == CjkScript::None) script = uiCjkScriptFor(authorOf(item));
      if (script != CjkScript::None) break;
    }
    setUiCjkNeeded(renderer, script);
  }

  /// For a screen pushed over a list (book details, book stats): loads the companion when this text
  /// needs it, and never releases one the screen underneath still draws with, since that screen
  /// does not re-check when it comes back.
  void addUiCjkNeededFor(GfxRenderer& renderer, const char* utf8) {
    const CjkScript script = uiCjkScriptFor(utf8);
    if (script != CjkScript::None) setUiCjkNeeded(renderer, script);
  }

  /// True when the built-in CJK subset (the floor every UI string falls back to) has the glyph.
  bool builtinCjkCovers(uint32_t cp) const;

  /// Scan a UTF-8 string for a CJK character the built-in subset cannot draw. The script
  /// returned is the companion to ask for (simplified Chinese: its cut carries every hanzi, and
  /// the chooser falls back to any CJK cut on the card), or None when every character renders.
  CjkScript uiCjkScriptFor(const char* utf8) const;

  /// Whether a family is a Japanese Gothic (sans-serif) face, one that is not, or one its name does not tell.
  enum class GothicKind : uint8_t { No, Yes, Unknown };
  static GothicKind gothicKind(const char* familyName);
  /// True when the reading font draws Japanese in Gothic itself, so a separate Gothic font has nothing to add.
  static bool readerFontIsGothic();
  /// The font id of the loaded Gothic Font, 0 when none is.
  int gothicFontId() const;
  /// For the open book: load the Gothic Font (SETTINGS.gothicFontFamilyName) beside the reader font and put it in
  /// the bookfonts map, or release it (false). Follows the setting and the reader's font and size on every call and
  /// on ensureLoaded(). Text Settings sets it too, so a reader sets its own answer again when that closes. The
  /// caller holds RenderLock. A no-op on boards without vector fonts.
  void setGothicNeeded(GfxRenderer& renderer, bool needed);
  /// True when this family is loaded as the Gothic Font.
  bool gothicFontIs(const char* familyName) const;

  /// Release every resident SD font -- the selected family, its companion fallback, their
  /// size-matched UI fallback registrations, and the glyph slabs FontCacheManager holds for
  /// them. For any screen that needs a large allocation and does not render book text: manga
  /// JPEG/PNG decoders (a 36-60 KB block) and the WiFi-backed font catalog (esp_wifi_init plus
  /// two TLS sessions) both call it. Strictly more than FontCacheManager::releaseAllFontMemory(),
  /// which frees the glyph slabs but leaves the SdCardFont objects themselves allocated. The
  /// saved selection is kept, and so is the JP-fallback policy; ensureLoaded() restores both when
  /// text rendering is needed again. To drop the Japanese companion for good, the caller says so
  /// with setCjkFallbackNeeded(renderer, CjkScript::None) -- releasing memory does not decide policy.
  /// A screen's own companion request (setUiCjkNeeded*) is dropped; the screen asks again.
  void releaseAllResidentFonts(GfxRenderer& renderer);

  /// Font ID of the loaded companion/fallback font (0 when none). See effective-reader-font
  /// substitution in EpubReaderActivity: when the SELECTED font can't carry a book's primary
  /// script, the companion becomes the reader font for that book so all layout and vertical
  /// positioning derives from a font that actually contains the glyphs.
  int companionFontId() const;

  /// The font a book of this script actually renders with: the selected face when it can carry
  /// the script, and the substitute when it cannot -- the companion for a Japanese book whose
  /// font has no CJK, the built-in serif for a Latin book whose font has no Latin (a CJK-only
  /// family; the companion is chosen for Japanese and would set an English book in a Japanese
  /// face). EVERY site that renders book text must ask this rather than getReaderFontId():
  /// layout, drawing and the settings preview alike, or they disagree about both face and size.
  int effectiveReaderFontId(CjkScript script) const;

  /// The companion that supplies the Latin letters of a CJK book whose reader font has none; 0 when
  /// the reader font has them, or no companion is loaded. Saved pages hold its glyph widths.
  int borrowedReaderFontId(CjkScript script) const;

  /// True when the currently selected reader font covers the codepoint. Built-in fonts are
  /// treated as Latin-complete and CJK-less (their CJK subset is a degraded fallback, not
  /// proper coverage).
  bool selectedFontCovers(uint32_t cp) const;

  /// True for SD families that are the CJK extension of a built-in family (NotoSansJP,
  /// NotoSerifJP, and the SC/TC Chinese cuts): hidden from font pickers and used automatically
  /// as the CJK glyph fallback instead of being selected directly.
  static bool isBuiltinCjkExtension(const std::string& familyName);
  /// The family behind the single Noto Sans picker row: the NotoSans family when installed,
  /// otherwise the first sans CJK cut (JP, then SC, then TC/HK). Null when there is neither.
  static const SdCardFontFamilyInfo* notoSansRowFamily(const SdCardFontRegistry* registry);
  /// True when an extension is hidden from the pickers because a Noto row stands for it: every
  /// serif cut (Noto Serif is built in) and every sans cut except one standing in for a missing
  /// NotoSans family.
  static bool isHiddenCjkExtension(const std::string& familyName, const SdCardFontRegistry* registry);
  /// The label a picker shows for an SD family: "Noto Sans" for the family behind that row,
  /// whichever folder it is, otherwise the family's own name.
  static std::string pickerLabel(const std::string& familyName, const SdCardFontRegistry* registry);
  /// Which script an extension family is cut for (None for any other family).
  static CjkScript extensionScript(const std::string& familyName);

  /// Families hidden from the picker that can nonetheless end up rendering the row named by
  /// `sdFamilyName` (empty for the built-in family `fontFamily`): the coverage variant that
  /// stands in for it (resolveSelectedFamily), and on a built-in row the JP companion that
  /// carries a CJK book (ensureCjkFallback + EpubReaderActivity::effectiveReaderFontId).
  /// Their installed sizes are therefore selectable on that row -- see readerFontPointSizes().
  ///
  /// Writes up to `cap` entries into `out` and returns how many. Static and registry-driven so
  /// the settings UI can ask without owning a font system.
  static constexpr uint8_t MAX_STAND_INS = 2;

  /// The family a book in `bookScript` renders with when `selected` is chosen: the Noto Sans cut
  /// for that script when `selected` is another script's cut standing in for the Noto Sans row
  /// (NotoSansSC for a saved NotoSansJP), otherwise `selected`.
  static std::string bookScriptCut(const SdCardFontRegistry* registry, const std::string& selected,
                                   CjkScript bookScript);
  /// The reader sizes the size pickers offer for a book in `bookScript` (None outside a book).
  static std::vector<uint8_t> selectablePointSizes(const SdCardFontRegistry* registry, CjkScript bookScript);
  static uint8_t readerStandInFamilies(const SdCardFontRegistry* registry, const char* sdFamilyName, uint8_t fontFamily,
                                       const SdCardFontFamilyInfo** out, uint8_t cap);

  /// True for SD families that only widen the coverage of a family the device already offers
  /// (NotoSerifExtended over the built-in Noto Serif, PagellaIPA over an installed Pagella).
  /// The picker shows the base alone and resolveSelectedFamily() decides which of the two is
  /// resident, so one typeface is one row. A variant whose base is NOT installed stays
  /// visible: collapsing a row must never make its glyphs unreachable. `registry` is where the
  /// base is looked up; a null registry can only match the built-in bases.
  static bool isCoverageVariant(const std::string& familyName, const SdCardFontRegistry* registry);

  /// Access the registry (e.g. for settings UI to enumerate available fonts).
  const SdCardFontRegistry& registry() const { return registry_; }

  /// Lazily load the exact CJK fallback size for a native Word Lookup font, from the selected
  /// family or, when that cannot draw the book's script, from the companion.
  void ensureWordLookupFallback(GfxRenderer& renderer, int primaryFontId, uint8_t pointSize);
  /// Unload what ensureWordLookupFallback() loaded, when the lookup session ends. A font loaded
  /// mid-session lands at the top of a busy heap; left resident it caps the largest free block
  /// for the rest of the reading session (measured: 51 KB -> 31 KB after one lookup).
  void releaseWordLookupFallback(GfxRenderer& renderer);

  /// Non-const access to the registry (for FontInstaller).
  SdCardFontRegistry& registry() { return registry_; }

  /// Mark the registry as needing re-discovery.
  /// Thread-safe: can be called from the web server task.
  void markRegistryDirty() { registryDirty_.store(true, std::memory_order_release); }
  // The same, if the file or folder just written, moved or deleted at `path` can be part of a font.
  void noteFileChange(const char* path) {
    if (SdCardFontRegistry::touchesFonts(path)) markRegistryDirty();
  }

  /// If the registry is dirty, re-scan the SD card now and clear the flag.
  /// Used by the web UI so uploaded/deleted fonts appear in the list
  /// without waiting for the reader activity to run ensureLoaded().
  void refreshIfDirty();

  /// Re-scan after an explicit font refresh, rearming transient retries.
  void refreshRegistry();

 private:
  /// Keep the global glyph fallback correct for the current selection:
  ///  - selected SD font renders Japanese -> it IS the fallback (any glyph on demand)
  ///  - otherwise (built-in or Latin-only SD font) -> auto-load the best CJK family from the
  ///    card (extension families first) at the reader size and use that
  ///  - no CJK family on the card -> the built-in jōyō-subset fallback captured at begin()
  void ensureSelectedLoaded(GfxRenderer& renderer, bool registryWasDirty);
  // Points a saved selection the picker no longer offers at the row that replaced it.
  void migrateHiddenSelection();
  // The wanted family is already loaded: true when nothing needs reloading, or when the family is
  // gone from the card and was unloaded.
  bool keepLoadedFamily(GfxRenderer& renderer, const std::string& wantedFamily, bool standingIn, bool registryWasDirty);

  /// Base family a coverage variant widens ("NotoSerifExtended" -> "NotoSerif"), or empty when
  /// the name carries none of the known suffixes. Does not check that the base exists.
  static std::string coverageVariantBase(const std::string& familyName);

  /// Installed variant standing in for `baseName`, or nullptr when the card has none.
  static const SdCardFontFamilyInfo* findCoverageVariant(const SdCardFontRegistry* registry,
                                                         const std::string& baseName);

  /// Point sizes the current reader row offers: its own family's sizes widened by its
  /// stand-ins'. The same set the pickers show, so a size the user can select is never snapped
  /// away by a load.
  std::vector<uint8_t> rowPointSizes() const;

  /// Family that should be resident for the current selection and reading context. Empty means
  /// "the built-in reader font, nothing to load". This is a runtime substitution only —
  /// SETTINGS.sdFontFamilyName keeps naming what the user actually picked.
  std::string resolveSelectedFamily() const;
  // True when the named face ships `pt` exactly (empty name = a built-in family). Drives the
  // stand-in choice in resolveSelectedFamily(): a size only a stand-in has must render with it.
  bool faceShipsSize(const std::string& familyName, uint8_t pt) const;

  /// Below this largest-free-block figure, ensureCjkFallback() drops the glyph caches before
  /// loading the companion. Set above the biggest single block that load asks for -- a broad CJK
  /// face's interval table at a large point size, measured at 26,592 B for NotoSansJP 20 -- so
  /// the release happens while it can still help rather than after the failure.
  static constexpr uint32_t COMPANION_LOAD_HEADROOM = 40 * 1024;

  void ensureCjkFallback(GfxRenderer& renderer, uint8_t pointSize);
  // Families to try as the CJK companion, best match first.
  std::vector<const SdCardFontFamilyInfo*> companionCandidates(const std::string& selected) const;
  // True when `fam` now serves as the companion. False when it fails to load or lacks CJK or Latin.
  bool tryCompanion(GfxRenderer& renderer, const SdCardFontFamilyInfo& fam, uint8_t loadPt);
  void updateGlobalFallback(GfxRenderer& renderer);
  bool loadedFamilyCovers(const SdCardFontManager& mgr, const std::string& name, uint32_t cp) const;
  // The script the companion is wanted for: the open book's, else the UI's, else the one a Chinese
  // UI language needs for every menu (the built-in CJK subset is the Japanese set).
  CjkScript activeCjkScript() const;
  // The codepoint a face must carry to count as covering that script.
  uint32_t cjkProbe() const { return cjk::probeCodepoint(activeCjkScript()); }
  bool cjkFallbackNeeded() const { return activeCjkScript() != CjkScript::None; }
  // Send each UI font to the loaded font that draws what the built-in lacks, at the UI font's size,
  // or to none. Call it after every load and unload, and never while the render task may be drawing.
  void updateUiFallbacks(GfxRenderer& renderer);
  // Where the UI fonts get the glyphs of a selected .cpfont family: nowhere (it has no more scripts
  // than the built-ins), its reader size scaled, or its own cuts at the UI sizes.
  enum class UiGlyphs : uint8_t { None, ReaderSize, OwnSizes };
  UiGlyphs selectedUiGlyphs(const GfxRenderer& renderer) const;
  // Load the UI sizes of the selected .cpfont family, or unload them when its reader size serves the
  // UI. Safe to call repeatedly: sizes already loaded are kept.
  void loadUiSizes(GfxRenderer& renderer);
  uint8_t companionPointSize() const;

  SdCardFontManager fallbackManager_;
  // The other Chinese script's cut, loaded for a dictionary session (see loadLookupVariant).
  SdCardFontManager variantManager_;
  bool lookupVariantTried_ = false;  // this dictionary session already tried to load it
  void loadLookupVariant(GfxRenderer& renderer, uint8_t pointSize);
  void unloadLookupVariant(GfxRenderer& renderer);
  void ensureWordLookupFonts(GfxRenderer& renderer, int primaryFontId, uint8_t pointSize);
  const EpdFontFamily* defaultGlobalFallback_ = nullptr;
  // Script of the open book (None = a Latin book: no companion wanted).
  CjkScript cjkScript_ = CjkScript::None;
  // Script the UI asked a companion for while no book is open (see setUiCjkNeeded).
  CjkScript uiCjkScript_ = CjkScript::None;
  // A companion on the card did not load at the last try, as on a low heap. False if the card has none that fits.
  bool companionLoadFailed_ = false;
  bool loadUiCpfonts(const SdCardFontFamilyInfo& family, GfxRenderer& renderer);
  void restoreBuiltinUiFonts(GfxRenderer& renderer);
  void handleMissingFamily() const;
  // Re-scan when another task marked the registry dirty. True when it did.
  bool rediscoverIfDirty();

#if CROSSPOINT_VECTOR_FONTS
  // --- Vector (.ttf/.otf) font path (FreeInkFont via TtfEpdFont) -------------
  // Load/refresh the selected TTF family at the current reader size, register
  // it with the renderer, and track it so ensureSdCardFontReady() rebuilds its
  // glyph set per page. registryWasDirty forces a reload even if unchanged.
  void loadTtfFamily(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, bool registryWasDirty);
  // Unregister + free the active TTF font (and its UI-size fallbacks), if any.
  void unloadTtf(GfxRenderer& renderer);
  // Load the TTF at each built-in UI size, so UI text (book titles, list rows, menus,
  // status bar) in scripts the built-in fonts lack renders in the chosen TTF.
  void loadTtfUiSizes(GfxRenderer& renderer);
  void unloadTtfUiSizes(GfxRenderer& renderer);
  // Style source arrays hold 4 entries: 0=regular (required), 1=bold,
  // 2=italic, 3=bold-italic. The reader and UI can share the same slot.
  struct TtfSource;
  // Streams the file from SD (its first 1 MB cached in PSRAM). keepResident instead reads a file of
  // up to 6 MB whole into RAM when the heap allows: the CJK companion, whose glyphs every page faults.
  // `primary`: the family's regular file, which gets the large outline block cache (PSRAM boards).
  bool openTtfSourceInto(TtfSource& source, const std::string& path, bool keepResident, bool primary);
  // Open every style file the family ships. False if regular failed to open.
  bool openTtfFamilySources(const SdCardFontFamilyInfo& family, TtfSource* sources);
  // A vector CJK extension (NotoSerifJP.ttf) as the CJK companion: the .cpfont manager cannot
  // load it, so it goes through the FreeInkFont engine like the selected TTF does.
  bool loadCompanionTtf(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize);
  void unloadCompanionTtf(GfxRenderer& renderer);
  // The Gothic Font of the open book, with what it was loaded for.
  struct GothicFace;
  void syncGothic(GfxRenderer& renderer, bool registryWasDirty);
  std::unique_ptr<GothicFace> loadGothic(const SdCardFontFamilyInfo& family, GfxRenderer& renderer);
  // Drives the open face at the reader's size and gives it to the renderer; replaces an earlier size.
  static bool registerGothic(GothicFace& face, GfxRenderer& renderer);
  static void unregisterGothic(GothicFace& face, GfxRenderer& renderer);
  void unloadGothic(GfxRenderer& renderer);
  // Closes one source's file and frees its buffers.
  static void closeTtfSource(TtfSource& source);
  // Register every present source with `font` (shared bytes / file handles).
  static void addTtfSources(TtfEpdFont& font, TtfSource* sources);
  // Close/free all style sources.
  void releaseTtfSources(TtfSource*& sources, const TtfSource* other);
  TtfSource* unusedTtfSources(const TtfSource* other);
  bool canShareTtfSources(const TtfSource* sources) const;
  // Load `family` at the three UI sizes and bind the UI font slots to it.
  bool loadUiTtf(const SdCardFontFamilyInfo& family, GfxRenderer& renderer);
  // Unbind and free the vector UI font, if one is loaded.
  void unloadUiTtf(GfxRenderer& renderer);
  // The selected TTF as the dictionary panel's fallback at its own size, for what the built-in
  // panel font lacks (IPA, rarer Latin). False when no TTF is loaded or the face failed to build.
  bool mapTtfForLookup(GfxRenderer& renderer, int primaryFontId, uint8_t pointSize);
  void releaseTtfLookup(GfxRenderer& renderer);
#ifdef BOARD_HAS_PSRAM
  // Reads the source's prefix into PSRAM once, when it is first read.
  static void fillPrefix(TtfSource& s);
#endif
  // ReadFn for streamed sources: serves the PSRAM prefix cache first, SD after.
  static unsigned long prefixRead(void* ctx, unsigned long offset, unsigned char* buffer, unsigned long count);
#ifdef BOARD_HAS_PSRAM
  // The card read behind the block cache.
  static unsigned long cardRead(void* ctx, unsigned long offset, unsigned char* buffer, unsigned long count);
  static void releaseBlockCache(TtfSource& source);
  static void allocateBlockCache(TtfSource& source, bool primary);
#endif
#endif  // CROSSPOINT_VECTOR_FONTS

  SdCardFontRegistry registry_;
  SdCardFontManager manager_;
  // What ensureWordLookupFallback() mapped for the session, with the built-in font each stands
  // in for. Two: the definition body and the panel header.
  struct LookupExtra {
    int primaryFontId = 0;
    int sdFontId = 0;
    bool companion = false;  // fallbackManager_'s font rather than manager_'s
    bool loaded = false;     // loaded for the session, to unload at its end; else only mapped
  };
  void rememberLookupMapping(int primaryFontId, int sdFontId, bool companion, bool loaded);
  void lendUiFontsForLookup(GfxRenderer& renderer, int sdFontId, uint8_t pointSize, uint8_t latinPointSize);
  // nonCjkFirst: see EpdFontFamily::setFallback().
  void borrowFamilyFallbackForLookup(GfxRenderer& renderer, int sdFontId, const EpdFontFamily* builtin,
                                     bool nonCjkFirst);
  // Point size of the built-in the resident companion takes its Latin from during a lookup
  // session; 0 outside one.
  uint8_t lookupLatinPointSize_ = 0;
  LookupExtra lookupExtras_[2];
  // What each font the lookup session borrowed fell back to before, per font.
  struct LookupFallbackSaved {
    int sdFontId = 0;
    const EpdFontFamily* fallback = nullptr;
    bool nonCjkFirst = false;
  };
  LookupFallbackSaved lookupFallbackSaved_[2];
  // One font serving every UI size, scaled. latinPointSize: the size of the built-in it takes Latin from.
  struct SharedUiFont {
    int fontId = 0;
    uint8_t pointSize = 0;
    uint8_t latinPointSize = 0;
  };
  // The companion font lent to the UI fonts for the lookup session (see ensureWordLookupFallback).
  SharedUiFont lookupUi_;
  // A custom UI font in the UI font slots (see applyUiFont).
  SdCardFontManager uiCpfonts_;
  const EpdFontFamily* builtinUiFonts_[3] = {};
  char activeUiFontName_[SdCardFontRegistry::FAMILY_NAME_CAPACITY] = "";
  std::atomic<bool> registryDirty_{false};

#if CROSSPOINT_VECTOR_FONTS
  void scanSavedFamilies(bool automaticRetry);
  bool readerFontUnavailable_ = false;
  bool uiFontRecoveryPending_ = false;
  // A successful scan must not rearm the other role's spent retry.
  bool readerFontRetrySpent_ = false;
  bool uiFontRetrySpent_ = false;
  std::atomic<bool> uiTtfFailed_{false};

  // One style source file. SMALL files are read fully into `bytes` (resident,
  // PSRAM when present); LARGE files stream from `file` (kept open) so a multi-MB
  // file never sits in RAM. All faces (reader + UI sizes) share these sources.
  struct TtfSource {
    // Resident form: the whole file. Streamed form: a PSRAM prefix cache of the
    // file head (cmap/loca/hmtx) — empty when PSRAM couldn't fund it.
    freeink::font::PsramVector<uint8_t> bytes;
    HalFile file;  // open handle (streamed form)
    bool streamed = false;
    unsigned long size = 0;
    bool present = false;
    std::atomic<bool>* uiReadFailed = nullptr;
#ifdef BOARD_HAS_PSRAM
    // Streamed form: prefix bytes to cache on the first read (0 once claimed). `bytes` is read only
    // after prefixReady, since the loop and render tasks can read one shared source at once.
    std::atomic<size_t> prefixWanted{0};
    std::atomic<bool> prefixReady{false};
    // Blocks of the file past the prefix (glyph outlines), so a glyph drawn again at another size,
    // or loaded twice in one fault (metrics, then bitmap), does not go back to the card.
    HalMemory::PsramBuffer blockStore;
    size_t blockBytes = 0;  // counted against the shared block-cache budget
    StreamBlockCache blocks;
#endif
  };

  // Sources outlive the FreeType faces that borrow them. The reader and UI
  // can each use a slot or share one slot when both use the same family.
  TtfSource sourceSlots_[2][4];
  // Zero for an unused slot or one missing a selected style.
  uint32_t sourceSlotGenerations_[2] = {};
  std::unique_ptr<TtfEpdFont> ttf_;
  TtfSource* ttfSources_ = nullptr;
  std::string ttfFamily_;     // loaded vector family name ("" = none)
  int ttfFontId_ = 0;         // renderer font id for ttf_ (0 = none)
  uint8_t ttfPointSize_ = 0;  // size ttf_ was built at
  // UI-size TTF fallbacks (share ttfSources_); parallel to their renderer font ids.
  std::vector<std::unique_ptr<TtfEpdFont>> ttfUi_;
  std::vector<int> ttfUiIds_;
  // Panel-size faces for a word lookup session (body and header): sized variants of ttf_ that
  // share its FreeType faces, so they must be freed before ttf_ is reloaded or freed.
  struct TtfLookupFace {
    std::unique_ptr<TtfEpdFont> font;
    int fontId = 0;
    uint8_t pointSize = 0;
  };
  TtfLookupFace ttfLookup_[2];
  // The CJK companion when it is a vector family (see loadCompanionTtf).
  std::unique_ptr<TtfEpdFont> companionTtf_;
  TtfSource companionTtfSource_;
  std::string companionTtfFamily_;
  int companionTtfFontId_ = 0;
  uint8_t companionTtfPointSize_ = 0;
  std::unique_ptr<GothicFace> gothic_;
  bool gothicNeeded_ = false;
  // UI and reader can share a current, complete source slot for the same family.
  // uiTtf_[0] owns the FreeType faces; the other two are sized variants of it.
  TtfSource* uiTtfSources_ = nullptr;
  std::unique_ptr<TtfEpdFont> uiTtf_[3];
#endif  // CROSSPOINT_VECTOR_FONTS
};

// Global SD card font system instance (defined in main.cpp).
extern SdCardFontSystem sdFontSystem;
