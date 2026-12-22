"""Compile SdCardFontSystem's font selection and switch between text profiles with TTF, .cpfont and built-in fonts."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/SdCardFontSystem.cpp").read_text()


def body(signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]


harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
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

struct Esp { uint32_t getMaxAllocHeap() { return 1 << 20; } uint32_t getFreeHeap() { return 1 << 20; } } ESP;
struct FontCacheManager { void releaseAllFontMemory() {} };
struct FontCoverage {
  bool latin, japanese;
  bool hasCodepoint(uint32_t cp) const { return cp < 0x250 ? latin : cp > 0x2E80 && cp < 0xA000 && japanese; }
};
struct GfxRenderer {
  int uiFont = 0;  // the font the UI rows are sent to
  std::map<int, FontCoverage> fonts;
  const std::map<int, FontCoverage>& getFontMap() const { return fonts; }
  void setFallbackFont(int, int sdFontId) { uiFont = sdFontId; }
  FontCacheManager* getFontCacheManager() { return nullptr; }
  void setFaceScale(int, int, int, bool, bool) {}
};
struct File { uint8_t pointSize = 14; };
struct SdCardFontFamilyInfo {
  std::string name{};
  bool vector, latin, japanese;
  File file{};
  const File* findNearestSize(uint8_t) const { return &file; }
};
std::vector<SdCardFontFamilyInfo> card = {
    {"LatinTtf", true, true, false},      {"KanaTtf", true, false, true},       {"LatinCp", false, true, false},
    {"CompanionTtf", true, true, true},   {"CompanionCp", false, true, true}};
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
  void clearSdFontFamily() { sdFontFamilyName.clear(); }
} SETTINGS;
void snapFontPointSizeTo(uint8_t) {}
uint8_t snapToNearestPointSize(const std::vector<uint8_t>&, uint8_t pt) { return pt; }
enum class CjkScript : uint8_t { None, Japanese };

struct Manager {
  int id = 0;
  std::string name{};
  int loads = 0;
  const std::string& currentFamilyName() const { return name; }
  uint8_t currentPointSize() const { return 14; }
  int getFontId(const std::string&) const { return id; }
  size_t extraCount() const { return 0; }
  void unloadExtras(GfxRenderer&) {}
  bool loadFamily(const SdCardFontFamilyInfo& f, GfxRenderer& r, uint8_t) {
    if (!name.empty()) unloadAll(r);
    name = f.name;
    r.fonts[id] = {f.latin, f.japanese};
    loads++;
    return true;
  }
  void unloadAll(GfxRenderer& r) { name.clear(); r.uiFont = 0; }
};
struct Face {
  std::string name{};
  uint8_t pointSize() const { return 10; }
  bool coversCodepoint(uint32_t cp) const { return cp < 0x2E80 ? family(name)->latin : family(name)->japanese; }
};

constexpr int CPFONT_ID = 6, COMPANION_ID = 7, TTF_UI_ID = 9;
struct UiFontSize { int fontId; uint8_t pointSize; };
constexpr UiFontSize kUiFontSizes[] = {{100, 10}};

struct SdCardFontSystem {
  static constexpr uint32_t COMPANION_LOAD_HEADROOM = 40 * 1024;
  static constexpr int TTF_COMPANION_ID = 8;
  Registry registry_;
  Manager manager_{CPFONT_ID}, fallbackManager_{COMPANION_ID};
  std::vector<std::unique_ptr<Face>> ttfUi_;
  std::vector<int> ttfUiIds_;
  std::unique_ptr<Face> ttf_, companionTtf_;
  std::string ttfFamily_, companionTtfFamily_;
  uint8_t ttfPointSize_ = 14, companionTtfPointSize_ = 0;
  int companionTtfFontId_ = 0;
  bool readerFontUnavailable_ = false;
  CjkScript cjkScript_ = CjkScript::None;
  std::string companionName = "CompanionTtf";
  int ttfLoads = 0, companionTtfLoads = 0;

  void migrateHiddenSelection() {}
  std::string resolveSelectedFamily() const { return SETTINGS.sdFontFamilyName; }
  std::vector<uint8_t> rowPointSizes() const { return {14}; }
  void handleMissingFamily() const {}
  bool keepLoadedFamily(GfxRenderer&, const std::string&, bool, bool) { return true; }
  void registerUiSizes(Manager& m, const SdCardFontFamilyInfo&, GfxRenderer& r) { r.uiFont = m.id; }
  void loadTtfFamily(const SdCardFontFamilyInfo& f, GfxRenderer& r, bool) {
    if (ttf_ && ttfFamily_ == f.name && ttfPointSize_ == SETTINGS.fontPointSize) return;
    ttfLoads++;
    ttfPointSize_ = SETTINGS.fontPointSize;
    if (ttf_ && ttfFamily_ == f.name) return;  // a new size keeps the UI sizes
    unloadTtf(r);
    ttf_ = std::make_unique<Face>(Face{f.name});
    ttfFamily_ = f.name;
    ttfUi_.push_back(std::make_unique<Face>(Face{f.name}));
    ttfUiIds_ = {TTF_UI_ID};
    r.uiFont = TTF_UI_ID;
  }
  void unloadTtf(GfxRenderer& r) {
    ttf_.reset();
    ttfUi_.clear();
    ttfUiIds_.clear();
    ttfFamily_.clear();
    r.uiFont = 0;
  }
  bool loadCompanionTtf(const SdCardFontFamilyInfo& f, GfxRenderer&, uint8_t pt) {
    companionTtf_ = std::make_unique<Face>(Face{f.name});
    companionTtfFamily_ = f.name;
    companionTtfPointSize_ = pt;
    companionTtfFontId_ = TTF_COMPANION_ID;
    companionTtfLoads++;
    return true;
  }
  void unloadCompanionTtf(GfxRenderer&) { companionTtf_.reset(); companionTtfFamily_.clear(); companionTtfFontId_ = 0; }
  void lendCompanionToUiFonts(GfxRenderer& r, int id, uint8_t) { r.uiFont = id; }
  bool loadedFamilyCovers(const Manager& m, const std::string& name, uint32_t cp) const {
    if (ttf_ && ttfFamily_ == name) return ttf_->coversCodepoint(cp);
    return m.name == name && Face{name}.coversCodepoint(cp);
  }
  uint32_t cjkProbe() const { return 0x3042; }
  bool cjkFallbackNeeded() const { return cjkScript_ != CjkScript::None; }
  std::vector<const SdCardFontFamilyInfo*> companionCandidates(const std::string&) const {
    return {family(companionName)};
  }

  void setupUiFallbacks(GfxRenderer& renderer);
  void ensureSelectedLoaded(GfxRenderer& renderer, bool registryWasDirty);
  bool tryCompanion(GfxRenderer& renderer, const SdCardFontFamilyInfo& fam, uint8_t loadPt, bool selectedHasCjk);
  void ensureCjkFallback(GfxRenderer& renderer, uint8_t pointSize);

  void use(GfxRenderer& r, const std::string& font, CjkScript script) {
    SETTINGS.sdFontFamilyName = font;
    cjkScript_ = script;
    ensureSelectedLoaded(r, false);
    ensureCjkFallback(r, 14);
  }
  bool hasCompanion() const { return companionTtf_ || !fallbackManager_.name.empty(); }
};
constexpr uint8_t UI_FALLBACK_POINT_SIZE = 12;
""" + "".join(body(s) for s in (
    "void SdCardFontSystem::ensureSelectedLoaded(",
    "void SdCardFontSystem::setupUiFallbacks(",
    "bool SdCardFontSystem::tryCompanion(",
    "void SdCardFontSystem::ensureCjkFallback(",
)) + r"""
int main() {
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
      assert(!s.ttf_ && s.hasCompanion() && r.uiFont != 0);
      // Nothing changed: nothing is loaded again.
      s.use(r, "", JAPANESE);
      assert(s.ttfLoads == round);
      assert(s.companionTtfLoads + s.fallbackManager_.loads == round);
    }
    // Fonts changed inside a Japanese book: only the selected one is ever loaded, the companion serves the UI rows.
    s.use(r, "LatinTtf", JAPANESE);
    assert(s.ttfFamily_ == "LatinTtf" && s.manager_.name.empty() && s.hasCompanion() && r.uiFont != 0);
    const int before = s.companionTtfLoads + s.fallbackManager_.loads;
    s.use(r, "", JAPANESE);
    assert(!s.ttf_ && r.uiFont != 0);
    assert(s.companionTtfLoads + s.fallbackManager_.loads == before);
    s.use(r, "LatinCp", JAPANESE);
    assert(!s.ttf_ && s.manager_.name == "LatinCp" && s.hasCompanion() && r.uiFont != 0);
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.ttfFamily_ == "KanaTtf" && s.manager_.name.empty() && s.hasCompanion());
    s.use(r, "LatinCp", LATIN);
    assert(!s.ttf_ && s.manager_.name == "LatinCp" && !s.hasCompanion());

    // A TTF with Japanese letters serves the list rows before, in and after a Japanese book.
    s.use(r, "KanaTtf", LATIN);
    assert(r.uiFont == TTF_UI_ID);
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.hasCompanion() && r.uiFont == TTF_UI_ID);
    s.companionName = s.companionName == "CompanionCp" ? "CompanionTtf" : "CompanionCp";
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.hasCompanion() && r.uiFont == TTF_UI_ID);
    s.companionName = "LatinCp";  // no font on the card can be the companion
    s.use(r, "KanaTtf", JAPANESE);
    assert(!s.hasCompanion() && r.uiFont == TTF_UI_ID);
    s.companionName = companion;
    s.use(r, "KanaTtf", JAPANESE);
    const int loads = s.ttfLoads + s.companionTtfLoads + s.fallbackManager_.loads;
    s.use(r, "KanaTtf", JAPANESE);
    assert(s.ttfLoads + s.companionTtfLoads + s.fallbackManager_.loads == loads);
    s.use(r, "KanaTtf", LATIN);
    assert(!s.hasCompanion() && r.uiFont == TTF_UI_ID);
    // As releaseAllResidentFonts() after a word lookup: the companion goes, the TTF stays loaded.
    s.use(r, "KanaTtf", JAPANESE);
    if (!s.fallbackManager_.name.empty()) s.fallbackManager_.unloadAll(r);
    r.uiFont = 0;
    s.use(r, "KanaTtf", LATIN);
    assert(!s.hasCompanion() && r.uiFont == TTF_UI_ID);
    // The two profiles use the font at different sizes.
    s.use(r, "KanaTtf", JAPANESE);
    SETTINGS.fontPointSize = 18;
    s.use(r, "KanaTtf", LATIN);
    assert(!s.hasCompanion() && r.uiFont == TTF_UI_ID);
    SETTINGS.fontPointSize = 14;
    // A TTF without Japanese: the companion serves the rows in the book, the TTF again after it.
    s.use(r, "LatinTtf", JAPANESE);
    assert(s.hasCompanion() && r.uiFont != TTF_UI_ID);
    s.use(r, "LatinTtf", LATIN);
    assert(!s.hasCompanion() && r.uiFont == TTF_UI_ID);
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
