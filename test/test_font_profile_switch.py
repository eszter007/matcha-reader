"""Compile SdCardFontSystem's font selection and switch between text profiles with TTF, .cpfont and built-in fonts."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/SdCardFontSystem.cpp").read_text() + "".join(
    (ROOT / "src/activities/network" / name).read_text() for name in ("CrossPointWebServerActivity.cpp", "WifiStart.cpp"))


def body(signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]


FUNCTIONS = (
    "void SdCardFontSystem::ensureSelectedLoaded(",
    "SdCardFontSystem::UiGlyphs SdCardFontSystem::selectedUiGlyphs(",
    "void SdCardFontSystem::loadUiSizes(",
    "void SdCardFontSystem::updateUiFallbacks(",
    "bool SdCardFontSystem::tryCompanion(",
    "void SdCardFontSystem::ensureCjkFallback(",
    "void SdCardFontSystem::updateGlobalFallback(",
    "void SdCardFontSystem::setCjkFallbackNeeded(",
    "void SdCardFontSystem::setUiCjkNeeded(",
    "bool SdCardFontSystem::retryUiCjk(",
    "void SdCardFontSystem::releaseAllResidentFonts(",
    "void SdCardFontSystem::releaseForStorage(",
    "void SdCardFontSystem::restoreAfterRelease(",
    "void SdCardFontSystem::restoreBuiltinUiFonts(",
    "void SdCardFontSystem::rememberLookupMapping(",
    "void SdCardFontSystem::lendUiFontsForLookup(",
    "void SdCardFontSystem::borrowFamilyFallbackForLookup(",
    "void SdCardFontSystem::ensureWordLookupFonts(",
    "void SdCardFontSystem::releaseWordLookupFallback(",
)

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <IndicScripts.h>

#define CROSSPOINT_VECTOR_FONTS 1
template <typename... Args>
void ignore(const Args&...) {}
#define LOG_DBG(...) ignore(__VA_ARGS__)
#define LOG_ERR(...) ignore(__VA_ARGS__)
#define LOG_INF(...) ignore(__VA_ARGS__)

struct Esp { uint32_t getMaxAllocHeap() { return 1 << 20; } uint32_t getFreeHeap() { return 1 << 20; } } ESP;
namespace HalMemory {
struct Heap { size_t totalBytes = 0; };
Heap getPsramHeap() { return {}; }
}  // namespace HalMemory
struct SdCardFont {};
struct FontCacheManager { void releaseAllFontMemory() {} void setFallbackSdFont(SdCardFont*) {} };
struct EpdFontFamily {
  bool latin = false, greek = false, japanese = false;
  const EpdFontFamily* fallback = nullptr;
  bool nonCjkFirst = false;
  static inline const EpdFontFamily* global = nullptr;
  static void setGlobalFallback(const EpdFontFamily* f) { global = f; }
  bool hasCodepoint(uint32_t cp) const {
    return cp < 0x250 ? latin : cp >= 0x370 && cp < 0x400 ? greek : cp > 0x2E80 && cp < 0xA000 && japanese;
  }
  const EpdFontFamily* getFallback() const { return fallback; }
  bool fallbackIsFirstForNonCjk() const { return nonCjkFirst; }
};
struct Mapping {
  int fontId = 0;
  uint16_t cjk = 256, nonCjk = 256;
  bool operator==(const Mapping&) const = default;
};
struct GfxRenderer {
  std::map<int, EpdFontFamily> fonts;
  std::map<int, Mapping> mapped;
  const std::map<int, EpdFontFamily>& getFontMap() const { return fonts; }
  void insertFont(int id, const EpdFontFamily& f) { fonts.insert({id, f}); }
  void removeFont(int id) { fonts.erase(id); }
  void setFallbackFont(int primary, int id, uint16_t scale = 256, uint16_t nonCjk = 256) {
    mapped[primary] = {id, scale, nonCjk};
  }
  void clearFallbackFont(int primary) { mapped.erase(primary); }
  Mapping fallbackScaleFor(int primary) const { return mapped.count(primary) ? mapped.at(primary) : Mapping{}; }
  int fallbackFontFor(int primary) const { return fallbackScaleFor(primary).fontId; }
  void setFamilyFallback(int id, const EpdFontFamily* f, bool nonCjkFirst = false) {
    if (!fonts.count(id)) return;
    fonts[id].fallback = f;
    fonts[id].nonCjkFirst = f != nullptr && nonCjkFirst;
  }
  FontCacheManager* getFontCacheManager() { return nullptr; }
  void setFallbackSdFont(SdCardFont*) {}
  void setFaceScale(int, int, int, bool, bool) {}
};
struct File { uint8_t pointSize = 14; };
struct SdCardFontFamilyInfo {
  std::string name{};
  bool vector, latin, greek, japanese;
  std::vector<File> files{{12}, {14}, {16}, {18}};
  const File* findFile(uint8_t pt) const {
    for (const auto& f : files) if (f.pointSize == pt) return &f;
    return nullptr;
  }
  const File* findNearestSize(uint8_t pt) const { return findFile(pt) ? findFile(pt) : &files.front(); }
};
uint8_t bitmapUiSize(const SdCardFontFamilyInfo&, const uint8_t pointSize) { return pointSize; }
std::vector<SdCardFontFamilyInfo> card = {
    {"LatinTtf", true, true, false, false},     {"KanaTtf", true, false, false, true},
    {"LatinCp", false, true, false, false},     {"GreekCp", false, true, true, false, {{8}, {10}, {12}, {14}}},
    {"GreekBigCp", false, true, true, false},   {"KanaCp", false, false, false, true},      {"CompanionTtf", true, true, false, true},
    {"CompanionCp", false, true, false, true}};
const SdCardFontFamilyInfo* family(const std::string& name) {
  for (const auto& f : card) if (f.name == name) return &f;
  return nullptr;
}
struct Registry {
  bool scanCutShort() const { return false; }
  const SdCardFontFamilyInfo* findFamily(const std::string& name) const { return family(name); }
};
struct Settings {
  std::string sdFontFamilyName;
  uint8_t fontPointSize = 14;
  char uiFontFamilyName[16] = "";
  void clearSdFontFamily() { sdFontFamilyName.clear(); }
} SETTINGS;
void snapFontPointSizeTo(uint8_t) {}
uint8_t snapToNearestPointSize(const std::vector<uint8_t>&, uint8_t pt) { return pt; }
enum class CjkScript : uint8_t { None, Japanese };

// As the real one: the reader size first, then the sizes loaded beside it.
struct SdCardFontManager {
  struct Loaded { int id; uint8_t size; };
  int base = 0;
  std::string name{};
  int loads = 0;
  int extraRequests = 0;
  bool lowHeap = false;  // no size loads beside the reader's
  std::vector<Loaded> loaded{};
  SdCardFont font{};
  const std::string& currentFamilyName() const { return name; }
  uint8_t currentPointSize() const { return loaded.empty() ? 0 : loaded.front().size; }
  int getFontId(const std::string& wanted) const { return wanted == name && !name.empty() ? loaded.front().id : 0; }
  SdCardFont* loadedFont() { return &font; }
  size_t extraCount() const { return loaded.empty() ? 0 : loaded.size() - 1; }
  int fontIdForSize(uint8_t pt) const {
    const bool resident = std::any_of(loaded.begin(), loaded.end(), [pt](const Loaded& l) { return l.size == pt; });
    return resident ? base + pt : 0;
  }
  int loadFile(const SdCardFontFamilyInfo& f, GfxRenderer& r, uint8_t pt) {
    loaded.push_back({base + pt, pt});
    r.insertFont(base + pt, {f.latin, f.greek, f.japanese});
    return base + pt;
  }
  bool loadFamily(const SdCardFontFamilyInfo& f, GfxRenderer& r, uint8_t pt) {
    if (!name.empty()) unloadAll(r);
    name = f.name;
    loadFile(f, r, f.findNearestSize(pt)->pointSize);
    loads++;
    return true;
  }
  int loadFamilyExtraSize(const SdCardFontFamilyInfo& f, GfxRenderer& r, uint8_t pt) {
    extraRequests++;
    if (!f.findFile(pt)) return 0;
    if (fontIdForSize(pt)) return base + pt;
    return lowHeap ? 0 : loadFile(f, r, pt);
  }
  void unloadExtra(int id, GfxRenderer& r) {
    for (size_t i = 1; i < loaded.size(); i++) {
      if (loaded[i].id != id) continue;
      r.removeFont(id);
      loaded.erase(loaded.begin() + static_cast<std::ptrdiff_t>(i));
      return;
    }
  }
  void unloadExtras(GfxRenderer& r) { while (loaded.size() > 1) unloadExtra(loaded.back().id, r); }
  void unloadAll(GfxRenderer& r) {
    for (const auto& l : loaded) r.removeFont(l.id);
    loaded.clear();
    name.clear();
  }
};
struct Face {
  std::string name{};
  uint8_t size = 14;
  uint8_t pointSize() const { return size; }
  bool coversCodepoint(uint32_t cp) const { return cp < 0x2E80 ? family(name)->latin : family(name)->japanese; }
};

constexpr int CPFONT = 1000, COMPANION = 2000, TTF = 3000, TTF_UI = 4000, TTF_LOOKUP = 5000, TTF_COMPANION = 6000;
constexpr int PANEL_12 = 200, PANEL_14 = 201, PANEL_16 = 202;  // built-in reader fonts, always registered
struct UiFontSize { int fontId; uint8_t pointSize; };
constexpr UiFontSize kUiFontSizes[] = {{100, 8}, {101, 10}, {102, 12}};
const EpdFontFamily builtinUi[3] = {{true}, {true}, {true}};
const EpdFontFamily builtinCjk = {false, false, true};

struct SdCardFontSystem {
  static constexpr uint32_t COMPANION_LOAD_HEADROOM = 40 * 1024;
  Registry registry_;
  SdCardFontManager manager_{CPFONT}, fallbackManager_{COMPANION};
  std::vector<std::unique_ptr<Face>> ttfUi_;
  std::vector<int> ttfUiIds_;
  std::unique_ptr<Face> ttf_, companionTtf_;
  std::string ttfFamily_, companionTtfFamily_;
  uint8_t ttfPointSize_ = 14, companionTtfPointSize_ = 0;
  int companionTtfFontId_ = 0;
  bool readerFontUnavailable_ = false;
  bool lookupVariantTried_ = false;
  CjkScript cjkScript_ = CjkScript::None, uiCjkScript_ = CjkScript::None;
  bool companionLoadFailed_ = false, companionLowHeap = false;
  const EpdFontFamily* defaultGlobalFallback_ = &builtinCjk;
  const EpdFontFamily* builtinUiFonts_[3] = {&builtinUi[0], &builtinUi[1], &builtinUi[2]};
  std::string companionName = "CompanionTtf";
  int ttfLoads = 0, companionTtfLoads = 0, companionTries = 0;

  void migrateHiddenSelection() {}
  std::string resolveSelectedFamily() const { return SETTINGS.sdFontFamilyName; }
  std::vector<uint8_t> rowPointSizes() const { return {14}; }
  void handleMissingFamily() const {}
  bool keepLoadedFamily(GfxRenderer&, const std::string&, bool, bool) {
    return manager_.currentPointSize() == SETTINGS.fontPointSize;
  }
  bool rediscoverIfDirty() { return false; }
  void unloadLookupVariant(GfxRenderer&) {}
  void loadTtfFamily(const SdCardFontFamilyInfo& f, GfxRenderer& r, bool) {
    if (ttf_ && ttfFamily_ == f.name && ttfPointSize_ == SETTINGS.fontPointSize) return;
    ttfLoads++;
    const bool resize = ttf_ && ttfFamily_ == f.name;  // a new size keeps the UI sizes
    if (resize) r.removeFont(TTF + ttfPointSize_);
    if (!resize) unloadTtf(r);
    ttfPointSize_ = SETTINGS.fontPointSize;
    ttf_ = std::make_unique<Face>(Face{f.name, ttfPointSize_});
    ttfFamily_ = f.name;
    r.insertFont(TTF + ttfPointSize_, {f.latin, f.greek, f.japanese});
    if (resize) return;
    for (const auto& ui : kUiFontSizes) {
      ttfUi_.push_back(std::make_unique<Face>(Face{f.name, ui.pointSize}));
      ttfUiIds_.push_back(TTF_UI + ui.pointSize);
      r.insertFont(ttfUiIds_.back(), {f.latin, f.greek, f.japanese});
    }
  }
  void unloadTtf(GfxRenderer& r) {
    releaseTtfLookup(r);
    if (!ttf_) return;
    r.removeFont(TTF + ttfPointSize_);
    for (const int id : ttfUiIds_) r.removeFont(id);
    ttf_.reset();
    ttfUi_.clear();
    ttfUiIds_.clear();
    ttfFamily_.clear();
  }
  bool mapTtfForLookup(GfxRenderer& r, int primary, uint8_t pt) {
    if (!ttf_) return false;
    const int id = ttfPointSize_ == pt ? TTF + pt : TTF_LOOKUP + pt;
    if (id >= TTF_LOOKUP) r.insertFont(id, r.fonts.at(TTF + ttfPointSize_));
    r.setFallbackFont(primary, id);
    rememberLookupMapping(primary, id, false, false);
    return true;
  }
  void releaseTtfLookup(GfxRenderer& r) { for (int pt : {12, 14, 16}) r.removeFont(TTF_LOOKUP + pt); }
  bool loadCompanionTtf(const SdCardFontFamilyInfo& f, GfxRenderer& r, uint8_t pt) {
    companionTries++;
    if (companionLowHeap) return false;
    unloadCompanionTtf(r);
    companionTtf_ = std::make_unique<Face>(Face{f.name, pt});
    companionTtfFamily_ = f.name;
    companionTtfPointSize_ = pt;
    companionTtfFontId_ = TTF_COMPANION + pt;
    r.insertFont(companionTtfFontId_, {f.latin, f.greek, f.japanese});
    companionTtfLoads++;
    return true;
  }
  void unloadGothic(GfxRenderer&) {}
  void unloadCompanionTtf(GfxRenderer& r) {
    if (companionTtfFontId_) r.removeFont(companionTtfFontId_);
    companionTtf_.reset();
    companionTtfFamily_.clear();
    companionTtfFontId_ = 0;
  }
  std::string uiFont;
  CjkScript uiCjkNeeded() const { return uiCjkScript_; }
  const char* activeUiFontName() const { return uiFont.c_str(); }
  bool applyUiFont(GfxRenderer& r, const char* name) {
    restoreBuiltinUiFonts(r);
    uiFont = name;
    return true;
  }
  void ensureLoaded(GfxRenderer& r) { refresh(r); }
  bool loadedFamilyCovers(const SdCardFontManager& m, const std::string& name, uint32_t cp) const {
    if (ttf_ && ttfFamily_ == name) return ttf_->coversCodepoint(cp);
    return m.name == name && Face{name}.coversCodepoint(cp);
  }
  uint32_t cjkProbe() const { return 0x3042; }
  bool chineseUi = false;  // every menu needs the companion
  bool cjkFallbackNeeded() const {
    return cjkScript_ != CjkScript::None || uiCjkScript_ != CjkScript::None || chineseUi;
  }
  std::vector<const SdCardFontFamilyInfo*> companionCandidates(const std::string&) const {
    return {family(companionName)};
  }

  struct LookupExtra {
    int primaryFontId = 0, sdFontId = 0;
    bool companion = false, loaded = false;
  };
  LookupExtra lookupExtras_[2];
  struct LookupFallbackSaved {
    int sdFontId = 0;
    const EpdFontFamily* fallback = nullptr;
    bool nonCjkFirst = false;
  };
  LookupFallbackSaved lookupFallbackSaved_[2];
  uint8_t lookupLatinPointSize_ = 0;
  struct SharedUiFont {
    int fontId = 0;
    uint8_t pointSize = 0, latinPointSize = 0;
  };
  SharedUiFont lookupUi_;
  int companionFontId() const { return companionId(); }
  uint8_t companionPointSize() const { return companionTtf_ ? companionTtfPointSize_ : fallbackManager_.currentPointSize(); }

  enum class UiGlyphs : uint8_t { None, ReaderSize, OwnSizes };
  UiGlyphs selectedUiGlyphs(const GfxRenderer& renderer) const;
  void loadUiSizes(GfxRenderer& renderer);
  void updateUiFallbacks(GfxRenderer& renderer);
  void ensureSelectedLoaded(GfxRenderer& renderer, bool registryWasDirty);
  bool tryCompanion(GfxRenderer& renderer, const SdCardFontFamilyInfo& fam, uint8_t loadPt);
  void ensureCjkFallback(GfxRenderer& renderer, uint8_t pointSize);
  void updateGlobalFallback(GfxRenderer& renderer);
  void setCjkFallbackNeeded(GfxRenderer& renderer, CjkScript script);
  void setUiCjkNeeded(GfxRenderer& renderer, CjkScript script);
  bool retryUiCjk(GfxRenderer& renderer);
  void releaseAllResidentFonts(GfxRenderer& renderer);
  void releaseForStorage(GfxRenderer& renderer);
  void restoreAfterRelease(GfxRenderer& renderer);
  void restoreBuiltinUiFonts(GfxRenderer& renderer);
  void rememberLookupMapping(int primaryFontId, int sdFontId, bool companion, bool loaded);
  void lendUiFontsForLookup(GfxRenderer& renderer, int sdFontId, uint8_t pointSize, uint8_t latinPointSize);
  void borrowFamilyFallbackForLookup(GfxRenderer& renderer, int sdFontId, const EpdFontFamily* builtin, bool nonCjkFirst);
  void ensureWordLookupFonts(GfxRenderer& renderer, int primaryFontId, uint8_t pointSize);
  void releaseWordLookupFallback(GfxRenderer& renderer);

  void use(GfxRenderer& r, const std::string& font, CjkScript script) {
    SETTINGS.sdFontFamilyName = font;
    if (r.fonts.empty()) start(r);
    cjkScript_ = script;
    uiCjkScript_ = CjkScript::None;
    refresh(r);
  }
  // As ensureLoaded().
  void refresh(GfxRenderer& r) {
    ensureSelectedLoaded(r, false);
    ensureCjkFallback(r, SETTINGS.fontPointSize);
    updateGlobalFallback(r);
    updateUiFallbacks(r);
    check(r);
  }
  static void start(GfxRenderer& r) {
    for (const auto& ui : kUiFontSizes) r.insertFont(ui.fontId, {true});
    for (const int id : {PANEL_12, PANEL_14, PANEL_16}) r.insertFont(id, {true});
  }
  bool hasCompanion() const { return companionTtf_ || !fallbackManager_.name.empty(); }
  int readerId() const { return ttf_ ? TTF + ttfPointSize_ : manager_.getFontId(manager_.name); }
  int companionId() const {
    return companionTtf_ ? companionTtfFontId_ : fallbackManager_.getFontId(fallbackManager_.name);
  }
  // Nothing may point at a font that was unloaded, nor at a UI font's entry: applyUiFont() replaces those.
  static void check(const GfxRenderer& r) {
    const auto lives = [&r](const EpdFontFamily* f) {
      if (!f || f == &builtinCjk || (f >= builtinUi && f < builtinUi + 3)) return true;
      return std::any_of(r.fonts.begin(), r.fonts.end(), [f](const auto& e) { return e.first >= 200 && &e.second == f; });
    };
    assert(lives(EpdFontFamily::global));
    for (const auto& [id, f] : r.fonts) assert(lives(f.fallback));
    for (const auto& [primary, m] : r.mapped) assert(r.fonts.count(m.fontId));
  }
};
constexpr uint8_t UI_FALLBACK_POINT_SIZE = 12;
constexpr uint8_t BUILTIN_CJK_POINT_SIZE = 12;
""" + "".join(body(s) for s in FUNCTIONS) + r"""
// The end of File Transfer on a board that does not restart.
SdCardFontSystem sdFontSystem;
bool sleeping = false;
int locks = 0;
enum { WIFI_MODE_NULL, WIFI_ON };
struct {
  int mode = WIFI_ON;
  int getMode() const { return mode; }
  void softAPdisconnect(bool) {}
  void disconnect(bool) {}
} WiFi;
struct { void end() {} } MDNS;
namespace pluginevents { void refreshSubscriptions() {} }
struct RenderLock { RenderLock() { locks++; } };
int tokenRefreshes = 0;
int makeUiTarget(const GfxRenderer&) { return 0; }
void refreshSharedUiThemeTokens(int) { tokenRefreshes++; }
namespace wifistart {
void releaseFonts(GfxRenderer& renderer);
void reloadFonts(GfxRenderer& renderer);
}  // namespace wifistart
CjkScript releasedUiScript = CjkScript::None;
bool isDeepSleepStarted() { return sleeping; }
void silentRestart() { if (!sleeping) WiFi.mode = WIFI_MODE_NULL; }
void silentRestartToHomeTab(int) { silentRestart(); }
enum class HomeTab { Count };
void delay(int) {}
void stopDnsServer() {}
enum class WebServerActivityState { SHUTTING_DOWN };
struct Activity { void onExit() {} };
struct CrossPointWebServerActivity : Activity {
  GfxRenderer& renderer;
  std::unique_ptr<int> webServer{};
  WebServerActivityState state{};
  bool mdnsActive = false, isApMode = false;
  HomeTab exitTab = HomeTab::Count;
  explicit CrossPointWebServerActivity(GfxRenderer& r) : renderer(r) {}
  void onExit();
};
""" + "".join(body(s) for s in (
    "void wifistart::releaseFonts(",
    "void wifistart::reloadFonts(",
    "void CrossPointWebServerActivity::onExit(",
)) + r"""
// The font each UI size is sent to: `base` + its own point size, or `base` alone for one shared font.
bool uiFrom(const GfxRenderer& r, int base) {
  return std::all_of(std::begin(kUiFontSizes), std::end(kUiFontSizes),
                     [&](const UiFontSize& ui) { return r.fallbackFontFor(ui.fontId) == base + ui.pointSize; });
}
bool uiFromScaled(const GfxRenderer& r, int id, uint8_t size, uint8_t latinSize = 0) {
  return std::all_of(std::begin(kUiFontSizes), std::end(kUiFontSizes), [&](const UiFontSize& ui) {
    const auto scale = static_cast<uint16_t>(ui.pointSize * 256u / size);
    const auto latin = static_cast<uint16_t>(ui.pointSize * 256u / (latinSize ? latinSize : size));
    return r.fallbackScaleFor(ui.fontId) == Mapping{id, scale, latin};
  });
}
bool uiFromNothing(const GfxRenderer& r) {
  return std::none_of(std::begin(kUiFontSizes), std::end(kUiFontSizes),
                      [&](const UiFontSize& ui) { return r.fallbackFontFor(ui.fontId) != 0; });
}

// The UI sizes of a font with Greek take what they lack from the built-in UI fonts, also after the UI
// font changed.
void uiFontsCanBeReplaced() {
  SdCardFontSystem s;
  GfxRenderer r;
  s.use(r, "GreekCp", CjkScript::None);
  assert(uiFrom(r, CPFONT));
  s.applyUiFont(r, "");
  s.check(r);
  for (size_t i = 0; i < std::size(kUiFontSizes); i++) {
    assert(r.fonts.at(CPFONT + kUiFontSizes[i].pointSize).fallback == &builtinUi[i]);
  }
}

// A word lookup lends fonts to the panel. After it every font and mapping is as it was, whatever the
// selected font and the panel's size.
void lookupLeavesTheFontsAsTheyWere() {
  for (const char* companion : {"CompanionTtf", "CompanionCp"}) {
    for (const char* font : {"", "LatinTtf", "KanaTtf", "LatinCp", "GreekCp", "KanaCp"}) {
      for (const auto script : {CjkScript::None, CjkScript::Japanese}) {
        for (const uint8_t readerSize : {12, 14}) {
          for (const auto& [panel, size] : {std::pair<int, uint8_t>{PANEL_12, 12}, {PANEL_14, 14}, {PANEL_16, 16}}) {
            SdCardFontSystem s;
            GfxRenderer r;
            s.companionName = companion;
            SETTINGS.fontPointSize = readerSize;
            s.use(r, font, script);
            const auto mapped = r.mapped;
            const auto fonts = r.fonts;
            for (int lookup = 0; lookup < 2; lookup++) {
              for (int draw = 0; draw < 2; draw++) s.ensureWordLookupFonts(r, panel, size);
              s.check(r);
              if (s.ttf_ || !s.manager_.name.empty() || !s.fallbackManager_.name.empty()) {
                assert(r.fallbackFontFor(panel) != 0);
              }
              s.releaseWordLookupFallback(r);
              s.check(r);
              assert(r.mapped == mapped);
              assert(r.fonts.size() == fonts.size());
              for (const auto& [id, before] : fonts) {
                assert(r.fonts.at(id).fallback == before.fallback && r.fonts.at(id).nonCjkFirst == before.nonCjkFirst);
              }
            }
          }
        }
      }
    }
  }
  SETTINGS.fontPointSize = 14;
}

// The companion of a font without Japanese serves the panel and its UI lines, a TTF as well as a .cpfont, scaled
// from the reader's size. A TTF that has the kanji stays the panel's font beside a TTF companion.
void theCompanionServesThePanel() {
  for (const char* companion : {"CompanionTtf", "CompanionCp"}) {
    for (const char* font : {"", "LatinTtf", "LatinCp", "GreekCp"}) {
      SdCardFontSystem s;
      GfxRenderer r;
      s.companionName = companion;
      s.use(r, font, CjkScript::Japanese);
      s.ensureWordLookupFonts(r, PANEL_16, 16);
      assert(r.fallbackScaleFor(PANEL_16) == (Mapping{s.companionId(), 16 * 256 / 14, 256}));
      // Its Latin comes from the panel's own built-in font.
      assert(r.fonts.at(s.companionId()).fallback == &r.fonts.at(PANEL_16) && r.fonts.at(s.companionId()).nonCjkFirst);
      for (const auto& ui : kUiFontSizes) {
        const Mapping want{s.companionId(), static_cast<uint16_t>(ui.pointSize * 256 / 14),
                           static_cast<uint16_t>(ui.pointSize * 256 / 16)};
        assert(r.fallbackScaleFor(ui.fontId) == want);
      }
    }
  }
  SdCardFontSystem s;
  GfxRenderer r;
  s.use(r, "KanaTtf", CjkScript::Japanese);
  s.ensureWordLookupFonts(r, PANEL_16, 16);
  assert(s.companionTtf_ && r.fallbackScaleFor(PANEL_16) == Mapping{TTF_LOOKUP + 16});
}

// Before a transfer or USB Drive no font keeps a file open, and nothing points at one that did. The
// fonts come back afterwards.
void storageReleaseUnloadsEveryFont() {
  for (const char* companion : {"CompanionTtf", "CompanionCp"}) {
    for (const char* font : {"", "LatinTtf", "KanaTtf", "LatinCp", "GreekCp", "KanaCp"}) {
      for (const auto script : {CjkScript::None, CjkScript::Japanese}) {
        SdCardFontSystem s;
        GfxRenderer r;
        s.companionName = companion;
        s.use(r, font, script);
        const auto mapped = r.mapped;
        const auto fonts = r.fonts.size();
        s.releaseForStorage(r);
        s.check(r);
        assert(!s.ttf_ && !s.companionTtf_ && s.manager_.name.empty() && s.fallbackManager_.name.empty());
        assert(EpdFontFamily::global == &builtinCjk && uiFromNothing(r));
        s.refresh(r);
        assert(r.mapped == mapped && r.fonts.size() == fonts);
      }
    }
  }
}

// A touch board goes on without a restart after a file transfer: the lists have their glyphs, the companion
// they asked for and the UI font again. Nothing loads while Wi-Fi is on or when the device goes to sleep.
void fontsComeBackAfterFileTransfer() {
  for (const char* font : {"", "LatinTtf", "KanaTtf", "GreekCp", "KanaCp"}) {
    for (const auto ui : {CjkScript::None, CjkScript::Japanese}) {
      sdFontSystem = SdCardFontSystem();
      GfxRenderer r;
      strcpy(SETTINGS.uiFontFamilyName, "LatinTtf");
      sdFontSystem.use(r, font, CjkScript::None);
      sdFontSystem.setUiCjkNeeded(r, ui);
      sdFontSystem.applyUiFont(r, SETTINGS.uiFontFamilyName);
      const auto mapped = r.mapped;
      wifistart::releaseFonts(r);
      wifistart::releaseFonts(r);  // the server starts again after a lost connection
      sdFontSystem.releaseForStorage(r);
      assert(uiFromNothing(r) && sdFontSystem.uiFont.empty());
      WiFi.mode = WIFI_ON;
      locks = tokenRefreshes = 0;
      wifistart::reloadFonts(r);
      sleeping = true;
      CrossPointWebServerActivity(r).onExit();
      sleeping = false;
      assert(locks == 0 && uiFromNothing(r));
      CrossPointWebServerActivity(r).onExit();
      assert(locks == 1 && tokenRefreshes == 1 && sdFontSystem.uiFont == "LatinTtf");
      assert(r.mapped == mapped && sdFontSystem.uiCjkNeeded() == ui && releasedUiScript == CjkScript::None);
    }
  }
  SETTINGS.uiFontFamilyName[0] = '\0';
}

// The UI fonts are sent to what draws the glyphs they lack, whatever was loaded before: every state is
// reached from every other, also through a release.
void uiMappingFollowsWhatIsLoaded() {
  struct State {
    const char* font;
    CjkScript book, ui;
  };
  std::vector<State> states;
  for (const char* font : {"", "LatinTtf", "KanaTtf", "LatinCp", "GreekCp", "KanaCp"}) {
    states.push_back({font, CjkScript::None, CjkScript::None});
    states.push_back({font, CjkScript::Japanese, CjkScript::None});
    states.push_back({font, CjkScript::None, CjkScript::Japanese});
  }
  const auto enter = [](SdCardFontSystem& s, GfxRenderer& r, const State& state) {
    if (r.fonts.empty()) s.start(r);
    SETTINGS.sdFontFamilyName = state.font;
    s.setCjkFallbackNeeded(r, state.book);
    if (state.ui != CjkScript::None) s.setUiCjkNeeded(r, state.ui);
    s.refresh(r);
  };
  const auto expect = [](const SdCardFontSystem& s, const GfxRenderer& r, const State& state) {
    const std::string font = state.font;
    const bool japanese = state.book != CjkScript::None || state.ui != CjkScript::None;
    const bool lacksJapanese = font != "KanaTtf" && font != "KanaCp";
    assert(s.hasCompanion() == (japanese && s.companionName != "LatinCp"));
    // The companion has the reader's size in a book and 12 pt for the UI alone.
    if (s.hasCompanion() && lacksJapanese) {
      return assert(uiFromScaled(r, s.companionId(), state.book != CjkScript::None ? 14 : 12));
    }
    if (font == "LatinTtf" || font == "KanaTtf") return assert(uiFrom(r, TTF_UI));
    // Its letters come from the companion, or from the built-in 12 pt font.
    if (font == "KanaCp") return assert(uiFromScaled(r, s.readerId(), 14, s.hasCompanion() ? s.companionPointSize() : 12));
    if (font != "GreekCp") return assert(uiFromNothing(r));
    // Its own sizes would take the heap a Japanese book needs.
    if (state.book != CjkScript::None) return assert(uiFromScaled(r, s.readerId(), 14) && s.manager_.extraCount() == 0);
    assert(uiFrom(r, CPFONT));
  };
  for (const char* companion : {"CompanionTtf", "CompanionCp", "LatinCp"}) {  // LatinCp: none can be loaded
    for (const State& from : states) {
      for (const State& to : states) {
        for (const int release : {0, 1, 2}) {
          SdCardFontSystem s;
          GfxRenderer r;
          s.companionName = companion;
          enter(s, r, from);
          expect(s, r, from);
          if (release == 1) s.releaseAllResidentFonts(r);
          if (release == 2) s.releaseForStorage(r);
          s.check(r);
          enter(s, r, to);
          expect(s, r, to);
        }
      }
    }
  }
}

// The UI sizes a book dropped stay away while the companion serves the UI, and come back when it goes.
void uiSizesComeBackAfterTheCompanion() {
  SdCardFontSystem s;
  GfxRenderer r;
  s.chineseUi = true;
  s.use(r, "GreekCp", CjkScript::None);
  s.setCjkFallbackNeeded(r, CjkScript::Japanese);
  s.setCjkFallbackNeeded(r, CjkScript::None);
  assert(s.manager_.extraCount() == 0 && uiFromScaled(r, s.companionId(), 12));
  s.chineseUi = false;
  s.refresh(r);
  assert(!s.hasCompanion() && uiFrom(r, CPFONT));
}

// A list screen asks on every draw: only retryUiCjk() tries a failed load again, and only if a font is there to load.
void aFailedTitleFontIsTriedAgainOnRequest() {
  SdCardFontSystem s;
  GfxRenderer r;
  s.use(r, "", CjkScript::None);
  s.companionLowHeap = true;
  for (int draw = 0; draw < 3; draw++) s.setUiCjkNeeded(r, CjkScript::Japanese);
  assert(s.companionTries == 1 && !s.hasCompanion());
  assert(!s.retryUiCjk(r) && s.companionTries == 2);
  s.companionLowHeap = false;
  assert(s.retryUiCjk(r) && uiFromScaled(r, s.companionId(), 12));
  assert(!s.retryUiCjk(r) && s.companionTries == 3);

  SdCardFontSystem none;
  GfxRenderer q;
  none.companionName = "LatinTtf";
  none.use(q, "", CjkScript::None);
  none.setUiCjkNeeded(q, CjkScript::Japanese);
  assert(none.companionTries == 1 && !none.retryUiCjk(q) && none.companionTries == 1);
}

// Leaving a book asks for the UI sizes once, with or without a companion in it.
void uiSizesAreLoadedOnce() {
  for (const char* companion : {"CompanionTtf", "CompanionCp", "LatinCp"}) {
    SdCardFontSystem s;
    GfxRenderer r;
    s.companionName = companion;
    s.use(r, "GreekCp", CjkScript::Japanese);
    s.manager_.extraRequests = 0;
    s.setCjkFallbackNeeded(r, CjkScript::None);
    assert(uiFrom(r, CPFONT) && s.manager_.extraRequests == 3);
  }
}

// A UI size that did not load, or that the font does not ship, is drawn from the reader's size.
void aMissingUiSizeIsDrawnFromTheReaderSize() {
  SdCardFontSystem s;
  GfxRenderer r;
  s.manager_.lowHeap = true;
  s.use(r, "GreekCp", CjkScript::None);
  assert(uiFromScaled(r, s.readerId(), 14));
  SdCardFontSystem t;
  GfxRenderer q;
  t.use(q, "GreekBigCp", CjkScript::None);
  assert(q.fallbackScaleFor(100) == (Mapping{t.readerId(), 8 * 256 / 14, 8 * 256 / 14}));
  assert(q.fallbackScaleFor(102) == Mapping{CPFONT + 12});
}

// Font checks and releases during a lookup leave the panel's fonts to it.
void aLookupKeepsItsUiFont() {
  for (const char* font : {"", "LatinCp", "GreekCp"}) {
    SdCardFontSystem s;
    GfxRenderer r;
    s.companionName = "CompanionCp";
    s.use(r, font, CjkScript::Japanese);
    const auto before = r.mapped;
    s.ensureWordLookupFonts(r, PANEL_16, 16);
    const auto panel = r.mapped;
    assert(r.fallbackScaleFor(102) == (Mapping{COMPANION + 14, 12 * 256 / 14, 12 * 256 / 16}));
    s.refresh(r);
    assert(r.mapped == panel);
    // Its font goes: the UI fonts are not left pointing at it.
    s.releaseAllResidentFonts(r);
    for (const auto& ui : kUiFontSizes) assert(r.fallbackFontFor(ui.fontId) == 0);
    s.releaseWordLookupFallback(r);
    s.refresh(r);
    assert(r.mapped == before);
  }
}

int main() {
  uiFontsCanBeReplaced();
  lookupLeavesTheFontsAsTheyWere();
  theCompanionServesThePanel();
  storageReleaseUnloadsEveryFont();
  fontsComeBackAfterFileTransfer();
  uiMappingFollowsWhatIsLoaded();
  uiSizesComeBackAfterTheCompanion();
  uiSizesAreLoadedOnce();
  aFailedTitleFontIsTriedAgainOnRequest();
  aMissingUiSizeIsDrawnFromTheReaderSize();
  aLookupKeepsItsUiFont();
  constexpr auto LATIN = CjkScript::None, JAPANESE = CjkScript::Japanese;
  for (const char* companion : {"CompanionTtf", "CompanionCp"}) {
    // The Latin profile has a TTF with Japanese, the Japanese profile the built-in font.
    SdCardFontSystem s;
    GfxRenderer r;
    s.companionName = companion;
    for (int round = 1; round <= 3; round++) {
      s.use(r, "KanaTtf", LATIN);
      assert(s.ttfFamily_ == "KanaTtf" && !s.hasCompanion());
      s.use(r, "", JAPANESE);
      assert(!s.ttf_ && s.hasCompanion() && uiFromScaled(r, s.companionId(), 14));
      // Nothing changed: nothing is loaded again.
      s.use(r, "", JAPANESE);
      assert(s.ttfLoads == round);
      assert(s.companionTtfLoads + s.fallbackManager_.loads == round);
    }
    // Fonts changed inside a Japanese book: only the selected one is ever loaded, the companion serves the UI rows.
    s.use(r, "LatinTtf", JAPANESE);
    assert(s.ttfFamily_ == "LatinTtf" && s.manager_.name.empty() && s.hasCompanion() && uiFromScaled(r, s.companionId(), 14));
    const int before = s.companionTtfLoads + s.fallbackManager_.loads;
    s.use(r, "", JAPANESE);
    assert(!s.ttf_ && uiFromScaled(r, s.companionId(), 14));
    assert(s.companionTtfLoads + s.fallbackManager_.loads == before);
    s.use(r, "LatinCp", JAPANESE);
    assert(!s.ttf_ && s.manager_.name == "LatinCp" && s.hasCompanion() && uiFromScaled(r, s.companionId(), 14));
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.ttfFamily_ == "KanaTtf" && s.manager_.name.empty() && s.hasCompanion());
    s.use(r, "LatinCp", LATIN);
    assert(!s.ttf_ && s.manager_.name == "LatinCp" && !s.hasCompanion());

    // A TTF with Japanese letters serves the list rows before, in and after a Japanese book.
    s.use(r, "KanaTtf", LATIN);
    assert(uiFrom(r, TTF_UI));
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.hasCompanion() && uiFrom(r, TTF_UI));
    s.companionName = s.companionName == "CompanionCp" ? "CompanionTtf" : "CompanionCp";
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.hasCompanion() && uiFrom(r, TTF_UI));
    s.companionName = "LatinCp";  // no font on the card can be the companion
    s.use(r, "KanaTtf", JAPANESE);
    assert(!s.hasCompanion() && uiFrom(r, TTF_UI));
    s.companionName = companion;
    s.use(r, "KanaTtf", JAPANESE);
    const int loads = s.ttfLoads + s.companionTtfLoads + s.fallbackManager_.loads;
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.ttfLoads + s.companionTtfLoads + s.fallbackManager_.loads == loads);
    s.use(r, "KanaTtf", LATIN);
    assert(!s.hasCompanion() && uiFrom(r, TTF_UI));
    // A release after a word lookup: the .cpfont companion goes, the TTF stays loaded.
    s.use(r, "KanaTtf", JAPANESE);
    s.releaseAllResidentFonts(r);
    s.check(r);
    assert(s.ttf_);
    s.use(r, "KanaTtf", LATIN);
    assert(!s.hasCompanion() && uiFrom(r, TTF_UI));
    // The two profiles use the font at different sizes.
    s.use(r, "KanaTtf", JAPANESE);
    SETTINGS.fontPointSize = 18;
    s.use(r, "KanaTtf", LATIN);
    assert(!s.hasCompanion() && uiFrom(r, TTF_UI));
    SETTINGS.fontPointSize = 14;
    // A TTF without Japanese: the companion serves the rows in the book, the TTF again after it.
    s.use(r, "LatinTtf", JAPANESE);
    assert(s.hasCompanion() && uiFromScaled(r, s.companionId(), 14));
    s.use(r, "LatinTtf", LATIN);
    assert(!s.hasCompanion() && uiFrom(r, TTF_UI));
  }
}
"""

with tempfile.TemporaryDirectory(prefix="font-profile-switch-") as directory:
    cpp = Path(directory) / "switch.cpp"
    executable = Path(directory) / "switch"
    cpp.write_text(harness)
    subprocess.run(
        [os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
         *shlex.split(os.environ.get("CXXFLAGS", "")),
         "-UNDEBUG", "-I", str(ROOT / "lib/Utf8"), str(cpp), "-o", str(executable)],
        check=True,
    )
    subprocess.run([str(executable)], check=True)

print("Font profile switch checks passed")
