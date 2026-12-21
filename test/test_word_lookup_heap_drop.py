"""Run with python3 test/test_word_lookup_heap_drop.py (requires a host C++ compiler).

Compiles the word lookup's performLookup() and HeapCare::entryDropped() against stand-ins for the
lookup itself and the dictionary's low-heap flag: an entry dropped for heap is looked up again, and
a merge skipped for heap, which still shows the best entry, is not.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def method(path, start):
    """The definition that begins with `start`, up to its closing brace at column 0."""
    source = (ROOT / path).read_text()
    at = source.index(start)
    return source[at : source.index("\n}\n", at) + 3]


entry_dropped = method("src/activities/reader/JapaneseLookup.cpp", "bool HeapCare::entryDropped(")
perform_lookup = method(
    "src/activities/reader/EpubReaderWordLookupActivity.cpp", "void EpubReaderWordLookupActivity::performLookup()"
)

harness = r"""
#include <cassert>
#include <string>
#include <vector>
#define LOG_INF(...) ((void)0)
#define LOG_ERR(...) ((void)0)
struct EspStub {
  unsigned getMaxAllocHeap() const { return 0; }
} ESP;
struct GfxRenderer {};
struct RenderLock {
  RenderLock() {}
  ~RenderLock() {}
};
namespace DictIndex {
bool heapLimited = false;
bool consumeHeapLimited() {
  const bool limited = heapLimited;
  heapLimited = false;
  return limited;
}
}  // namespace DictIndex
int fontReleases = 0;
namespace japanese_lookup {
struct HeapCare {
  static void releaseBeforeRead(GfxRenderer&) {}
  static bool entryDropped(bool hasResult, bool hasText);
  static void releaseAfterDrop(GfxRenderer&, const char*) { fontReleases++; }
};
""" + entry_dropped + r"""
}  // namespace japanese_lookup

enum class SelectionWalk { NotStarted, Running, Done };
struct LookupCounter {
  int counted = 0;
  void count(const std::string&) { counted++; }
};
// One lookup's outcome: whether the dictionary found the word, whether heap ran short, the text.
struct Outcome {
  bool found;
  bool heapShort;
  std::string definition;
};
struct EpubReaderWordLookupActivity {
  GfxRenderer renderer;
  bool paged = false;
  bool pagedDefinition() const { return paged; }
  bool hasResult = false, lowMemoryResult = false, lastLookupHeapLimited = false, lookupInFlight = false;
  SelectionWalk selectionWalk = SelectionWalk::NotStarted;
  std::vector<int> selectionSpans;
  std::string resultHeadword, resultDefinition;
  std::vector<std::string> sectionText;
  LookupCounter lookupCounter;
  std::vector<Outcome> outcomes;
  size_t lookups = 0;
  void performLookupImpl() {
    const Outcome& o = outcomes[lookups++];
    hasResult = o.found;
    resultDefinition = o.definition;
    sectionText.clear();
    DictIndex::heapLimited = o.heapShort;
    // Paged, the split moves the text into pages and frees it.
    if (paged && !resultDefinition.empty()) {
      sectionText.push_back(resultDefinition);
      resultDefinition.clear();
    }
  }
  void performLookup();
};
""" + perform_lookup

harness += r"""

int main() {
  for (const bool paged : {false, true}) {
    // A merge skipped for heap still shows the best entry: one lookup, no low memory.
    {
      EpubReaderWordLookupActivity a;
      a.paged = paged;
      a.outcomes = {{true, true, "best entry"}};
      fontReleases = 0;
      a.performLookup();
      assert(a.lookups == 1 && fontReleases == 0);
      assert(a.hasResult && !a.lowMemoryResult && !a.lastLookupHeapLimited);
    }
    // An entry dropped for heap is looked up again after the fonts are freed.
    {
      EpubReaderWordLookupActivity a;
      a.paged = paged;
      a.outcomes = {{false, true, ""}, {true, false, "entry"}};
      fontReleases = 0;
      a.performLookup();
      assert(a.lookups == 2 && fontReleases == 1);
      assert(a.hasResult && !a.lowMemoryResult);
    }
    // Dropped twice: low memory.
    {
      EpubReaderWordLookupActivity a;
      a.paged = paged;
      a.outcomes = {{false, true, ""}, {false, true, ""}};
      a.performLookup();
      assert(a.lookups == 2 && a.lowMemoryResult);
    }
  }
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "heap_drop.cpp"
    executable = Path(directory) / "heap_drop"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Word lookup heap drop checks passed")
