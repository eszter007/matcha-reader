"""Run with python3 test/test_reader_chapter_lock.py (requires a host C++ compiler).

Compiles the reader's footnote list refresh, footnote panel and TOC position against stand-ins
that fail when the chapter, its footnote lists or the TOC are read without the render lock. The
render task replaces and builds the chapter and fills those lists while it holds that lock.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()


def method(start):
    """The definition that begins with `start`, up to its closing brace at column 0."""
    at = SOURCE.index(start)
    return SOURCE[at : SOURCE.index("\n}\n", at) + 3]


refresh = method("bool EpubReaderActivity::refreshSectionFootnotesIfBuilt()")
panel = method("void EpubReaderActivity::openFootnotesPanel()")
toc_index = method("int EpubReaderActivity::currentTocIndex() const")

harness = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#define LOG_ERR(...) ((void)0)

int locks = 0;  // render locks held by the test's only task
struct RenderLock {
  bool owned = true;
  RenderLock() { ++locks; }
  ~RenderLock() { unlock(); }
  void unlock() {
    if (owned) --locks;
    owned = false;
  }
};
void needLock() { assert(locks > 0); }

struct EspStub {
  size_t getMaxAllocHeap() const { return 1 << 20; }
  size_t getFreeHeap() const { return 1 << 20; }
} ESP;
constexpr size_t FOOTNOTE_HREF_LEN = 64;
struct FootnoteEntry {
  char number[8] = "1";
  std::string href = "notes.xhtml#a";
};
using SectionNotes = std::vector<std::pair<uint16_t, FootnoteEntry>>;

struct Chapter {
  bool building = false;
  int reads = 0;
  bool isBuilding() const {
    needLock();
    return building;
  }
  bool loadSectionFootnotes(SectionNotes& out) {
    needLock();
    ++reads;
    out.assign(2, {uint16_t{3}, FootnoteEntry{}});
    return true;
  }
  void findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const {
    needLock();
    pages.assign(anchors.size(), 2);
  }
};
struct VerticalLoad {
  bool loading() const {
    needLock();
    return false;
  }
};
struct TocItem {
  int spineIndex = 0;
  std::string anchor;
};
struct Epub {
  int getTocIndexForSpineIndex(int) const {
    needLock();
    return 0;
  }
  int getTocItemsCount() const {
    needLock();
    return 3;
  }
  TocItem getTocItem(int i) const {
    needLock();
    return {0, i == 1 ? "part2" : ""};
  }
};

struct FootnoteResult {
  std::string href;
};
struct ActivityResult {
  bool isCancelled = true;
  std::variant<FootnoteResult> data;
};
struct EpubReaderFootnotesActivity {
  const std::vector<FootnoteEntry>& entries;
  int start;
  EpubReaderFootnotesActivity(int, int, const std::vector<FootnoteEntry>& entries, const Epub*, int, int start)
      : entries(entries), start(start) {}
  void setPageTurnReversed(bool) {}
};

struct EpubReaderActivity {
  int renderer = 0;
  int mappedInput = 0;
  int currentSpineIndex = 0;
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  std::unique_ptr<Chapter> section = std::make_unique<Chapter>();
  std::unique_ptr<Chapter> verticalSection;
  VerticalLoad verticalLoad_;
  SectionNotes sectionFootnotes;
  std::vector<FootnoteEntry> currentPageFootnotes;
  std::vector<FootnoteEntry> footnotePanelEntries;
  int panelStart = -1;

  Chapter* chapter() const {
    needLock();
    return section.get();
  }
  int shownPage(int) const {
    needLock();
    return 3;
  }
  bool useReversedPageTurn() const { return false; }
  template <typename F>
  void startActivityForResult(std::unique_ptr<EpubReaderFootnotesActivity> a, F&&) {
    assert(locks == 0);  // a pushed screen is not started under the lock
    panelStart = a->start;
  }
  void navigateToHref(const std::string&, bool) {}
  void requestUpdate() {}

  bool refreshSectionFootnotesIfBuilt();
  void openFootnotesPanel();
  int currentTocIndex() const;
};
""" + refresh + panel + toc_index + r"""
int main() {
  {
    EpubReaderActivity a;
    assert(a.refreshSectionFootnotesIfBuilt());
    assert(a.sectionFootnotes.size() == 2 && a.section->reads == 1 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.openFootnotesPanel();
    assert(a.footnotePanelEntries.size() == 2 && a.panelStart == 0 && locks == 0);
  }
  {
    EpubReaderActivity a;
    assert(a.currentTocIndex() == 1 && locks == 0);
  }
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "chapter_lock.cpp"
    executable = Path(directory) / "chapter_lock"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Reader chapter lock checks passed")
