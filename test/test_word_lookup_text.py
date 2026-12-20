"""Run with python3 test/test_word_lookup_text.py (requires a host C++ compiler).

Compiles the word lookup's text constructor (the manga reader's entry point), its tap-to-word
mapping, its opening and its input before the panel opens, against stand-ins for the scan, the
dictionary and the input.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderWordLookupActivity.cpp").read_text()
CLASS = "EpubReaderWordLookupActivity::"


def method(start):
    """The definition that begins with `start`, up to its closing brace at column 0."""
    at = source.index(start)
    return source[at : source.index("\n}\n", at) + 3]


methods = "".join(
    method(s)
    for s in (
        CLASS + "EpubReaderWordLookupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,\n"
        "                                                           const std::string& text",
        "void " + CLASS + "initScanFromCacheOrBurst(",
        "void " + CLASS + "onEnter()",
        "int " + CLASS + "selectableForGlyph(",
        "bool " + CLASS + "handleWaitingInput()",
    )
)

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#define LOG_INF(...) ((void)0)
struct EspStub {
  unsigned getFreeHeap() const { return 0; }
  unsigned getMaxAllocHeap() const { return 0; }
} ESP;
struct GfxRenderer {};
struct MappedInputManager {
  enum class Button { Back, Confirm };
  bool back = false, confirm = false, power = false, side = false;
  bool wasReleased(Button b) const { return b == Button::Back ? back : confirm; }
};
namespace ReaderUtils {
bool wordLookupPowerClick(const MappedInputManager& input) { return input.power; }
bool wordLookupSideToggle(const MappedInputManager& input) { return input.side; }
}  // namespace ReaderUtils
struct Activity {
  Activity(const char*, GfxRenderer& r, MappedInputManager& input) : renderer(r), mappedInput(input) {}
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;
  int updates = 0, cancels = 0;
  void onEnter() {}
  void requestUpdate() { updates++; }
  void finishCancelled() { cancels++; }
};
struct HeapCare {
  int reclaims = 0;
  void reclaimAtOpen(GfxRenderer&, const char*) { reclaims++; }
};
// Words the stand-in scan finds, in order: first glyph and length.
struct Word {
  size_t start;
  uint8_t length;
};
struct WordSelectionScan {
  static constexpr uint16_t kNoRestoredCursor = 0xFFFF;
  struct GlyphRef {
    uint8_t matchLen{};
  };
  std::string text, glossary = "unset", cachePath;
  uint16_t cacheA = 0, cacheB = 0;
  bool cacheHit = false;
  std::vector<Word> plan;  // what further steps find
  size_t planned = 0;
  std::vector<GlyphRef> selectableGlyphs;
  std::vector<size_t> selectToAllIdx;
  uint16_t restoredCursorIndex = kNoRestoredCursor;
  void initFromUtf8Text(const std::string& t) { text = t; }
  void setBookGlossary(const std::string& path) { glossary = path; }
  bool tryLoadCache(const std::string& path, uint16_t a, uint16_t b) {
    cachePath = path;
    cacheA = a;
    cacheB = b;
    return cacheHit;
  }
  bool isDone() const { return planned >= plan.size(); }
  void step() {
    selectableGlyphs.push_back({plan[planned].length});
    selectToAllIdx.push_back(plan[planned].start);
    planned++;
  }
};
enum class Mode { Select, Definition };
struct SelectContext {
  int lookupAtX = -1, lookupAtY = -1;
};
enum class SelectionWalk { NotStarted, Running, Done };

struct EpubReaderWordLookupActivity : Activity {
  EpubReaderWordLookupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& text,
                               std::string scanCachePath, uint16_t pageIndex, uint16_t panelIndex,
                               int targetGlyph = -1);
  void onEnter();
  void initScanFromCacheOrBurst(const char* label);
  int selectableForGlyph(size_t glyph);
  bool handleWaitingInput();

  HeapCare heapCare;
  WordSelectionScan scan;
  Mode mode = Mode::Definition;
  SelectContext selectCtx;
  int openAtX = -1, openAtY = -1;
  int marksRequested = 0, marksBuilt = 0;
  int cursorIndex = 0;
  int targetGlyph = -1;
  std::string scanCachePath, bookCachePath;
  uint16_t scanSpine = 0, scanPage = 0;
  bool hasResult = false, lowMemoryResult = false, panelFailed = false, lookupInFlight = false;
  SelectionWalk selectionWalk = SelectionWalk::NotStarted;
  // Stand-ins: which cursor positions match, and what happened.
  std::vector<int> matching, unloadable, looked;
  int bursts = 0, steps = 0, panels = 0;
  void runInitialBurst(const char*) { bursts++; }
  bool stepScan(uint32_t) {
    steps++;
    if (!scan.isDone()) scan.step();
    return scan.isDone();
  }
  void performLookup() {
    looked.push_back(cursorIndex);
    hasResult = std::count(matching.begin(), matching.end(), cursorIndex) > 0;
    lowMemoryResult = std::count(unloadable.begin(), unloadable.end(), cursorIndex) > 0;
  }
  void openPanel() { panels++; }
  void refreshMarks() {}
  bool resolveOpenPoint() { return false; }
  void selectMiddleOfPage() {}
  void refreshCursorBoxes() {}
};
""" + methods + r"""

int main() {
  GfxRenderer renderer;
  MappedInputManager input;
  // The scan reads the bubble text, without a furigana glossary, keyed by page and panel.
  {
    EpubReaderWordLookupActivity a(renderer, input, "猫\x1e学校", "/c/wlscan.bin", 7, 2, 5);
    assert(a.scan.text == "猫\x1e学校");
    assert(a.scan.glossary.empty());
    assert(a.scan.cachePath == "/c/wlscan.bin" && a.scan.cacheA == 7 && a.scan.cacheB == 2);
    assert(a.heapCare.reclaims == 1 && a.bursts == 1 && a.targetGlyph == 5);
  }
  // A cache hit skips the opening burst.
  {
    EpubReaderWordLookupActivity a(renderer, input, "", "/c/wlscan.bin", 0, 1);
    a.bursts = 0;
    a.scan.cacheHit = true;
    a.initScanFromCacheOrBurst("text");
    assert(a.bursts == 0 && a.targetGlyph == -1);
  }

  // Tap to word: words at glyphs 0-1, 3 and 6-8.
  const auto withWords = [&](int target) {
    EpubReaderWordLookupActivity a(renderer, input, "", "", 0, 0, target);
    a.scan.plan = {{0, 2}, {3, 1}, {6, 3}};
    return a;
  };
  {
    auto a = withWords(-1);
    assert(a.selectableForGlyph(1) == 0);  // inside the first word
    assert(a.steps == 2 && !a.scan.isDone());  // mapped only until a word starts past it
    assert(a.selectableForGlyph(2) == 0);   // a gap one glyph from both: the earlier word
    assert(a.selectableForGlyph(5) == 2);   // nearer the next word
    assert(a.selectableForGlyph(8) == 2 && a.scan.isDone());
    assert(a.selectableForGlyph(40) == 2);  // past the end: the last word
  }
  {
    auto a = withWords(-1);
    a.scan.plan.clear();
    assert(a.selectableForGlyph(0) == -1);  // no words at all
  }

  // Opening: the picked word beats the remembered one, and is looked up once.
  {
    auto a = withWords(7);
    a.scan.step();
    a.scan.restoredCursorIndex = 0;
    a.matching = {2};
    a.onEnter();
    assert(a.cursorIndex == 2 && a.looked == std::vector<int>{2});
  }
  // Without a pick, the first word that matches; one that matched but could not load stops the search.
  {
    auto a = withWords(-1);
    while (!a.scan.isDone()) a.scan.step();
    a.matching = {2};
    a.unloadable = {1};
    a.onEnter();
    assert(a.cursorIndex == 1 && (a.looked == std::vector<int>{0, 1}));
  }

  // Before the panel opens: the side button bound to Word Lookup leaves, as Back and the power
  // click do. Only Confirm looks the word up again.
  {
    auto a = withWords(-1);
    a.panelFailed = true;
    input = {};
    assert(a.handleWaitingInput() && a.cancels == 0);
    input.side = true;
    assert(!a.handleWaitingInput() && a.cancels == 1 && a.looked.empty());
    input = {};
    input.power = true;
    assert(!a.handleWaitingInput() && a.cancels == 2);
    input = {};
    input.back = true;
    assert(!a.handleWaitingInput() && a.cancels == 3);
    input = {};
    input.confirm = true;
    assert(!a.handleWaitingInput() && a.looked.size() == 1 && !a.panelFailed && a.cancels == 3);
    // A found entry opens its panel before any input is read.
    input = {};
    input.side = true;
    a.hasResult = true;
    assert(!a.handleWaitingInput() && a.panels == 1 && a.cancels == 3);
  }
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "lookup.cpp"
    executable = Path(directory) / "lookup"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Word lookup text checks passed")
