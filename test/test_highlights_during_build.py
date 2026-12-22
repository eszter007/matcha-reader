"""Run with python3 test/test_highlights_during_build.py (requires a host C++ compiler).

Compiles the reader's methods for the vertical page that is drawn while its chapter is laid out. The section
counts that page only after the draw, so its highlights must not depend on the page count. Once the chapter
is ready, the page is drawn again only when it has a mark it did not show, and not under a waiting page turn.
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "\n".join(
    path.read_text() for path in sorted((ROOT / "src/activities/reader").glob("EpubReaderActivity*.cpp"))
)


def method(start):
    """The definition that begins with `start`, up to its closing brace at column 0."""
    at = SOURCE.index(start)
    return SOURCE[at : SOURCE.index("\n}\n", at) + 3]


methods = "".join(
    method(start)
    for start in (
        "bool EpubReaderActivity::keepEarlyPage(",
        "ClippingPage EpubReaderActivity::verticalClippingPage() const",
        "void EpubReaderActivity::drawVerticalClippingHighlights(",
        "bool EpubReaderActivity::verticalHighlightsChanged() const",
        "bool EpubReaderActivity::bookmarkMarkChanged()",
    )
)

harness = r"""
#undef NDEBUG
#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#define LOG_DBG(...) ((void)0)

struct ClippingPage {
  int page = 0;
  uint16_t pageCount = 0;
  int marginTop = 0, marginLeft = 0;
};
struct VerticalPage {
  bool isImagePage() const { return false; }
};
struct Clippings {
  uint32_t early = 7, ready = 7;  // cells highlighted during the layout and with the finished chapter
  mutable int drawn = 0;
  bool hasLiveSelection() const { return false; }
  uint32_t highlightedCells(const VerticalPage&, const ClippingPage& at) const {
    return at.pageCount == 0 ? early : ready;
  }
  uint32_t drawHighlights(const VerticalPage& page, const ClippingPage& at) const {
    ++drawn;
    return highlightedCells(page, at);
  }
};
struct {
  bool any = true;
  bool hasClippings() const { return any; }
} CLIPPINGS;
struct Section {
  VerticalPage page;
  int currentPage = 0;
  uint16_t pageCount = 0;
  bool building = true;
  bool isBuilding() const { return building; }
  const VerticalPage* getPage() const { return &page; }
};
struct {
  struct Spec {
    bool textLaneVisible(bool) const { return true; }
  };
  Spec statusBarSpec() const { return {}; }
} SETTINGS;
struct {
  bool hasTime() const { return false; }
} halClock;

struct EpubReaderActivity {
  std::unique_ptr<Section> verticalSection = std::make_unique<Section>();
  Clippings clippings_;
  struct {
    bool flag = false;
    bool pageBookmarked() const { return flag; }
  } bookmarks_;
  struct {
    bool drawn = true;
    bool pageDrawn() const { return drawn; }
    bool takeDrawnPage(int) { return drawn; }
  } verticalLoad_;
  struct {
    bool turn = false;
    bool turnRequested() const { return turn; }
  } yield_;
  struct {
    uint32_t frameBufferLoanCount() const { return 0; }
  } renderer;
  uint32_t earlyPageLoanCount_ = 0, shownHighlights_ = 0;
  bool earlyPageNeedsRepaint_ = false, onBookmark = false;
  std::atomic<bool> marksOwed_{false};
  int currentSpineIndex = 0, repaints = 0, snapshotsDropped = 0;
  void invalidatePageSnapshot() { ++snapshotsDropped; }

  ClippingPage clippingPage(int page, uint16_t count) const { return {page, count}; }
  void updateBookmarkFlag() { bookmarks_.flag = onBookmark; }
  struct {
    bool open = false;
    bool drawn() const { return open; }
  } panel_;
  bool repaintEarlyPageIfNeeded() {
    repaints += earlyPageNeedsRepaint_;
    earlyPageNeedsRepaint_ = false;
    return true;
  }
  void saveProgress(int, int, int) {}
  void markPageRendered() {}
  void showPendingSyncSaveError() {}

  bool keepEarlyPage(bool stillBuilding);
  ClippingPage verticalClippingPage() const;
  void drawVerticalClippingHighlights(const VerticalPage& vpage, int orientedMarginTop, int orientedMarginLeft);
  bool verticalHighlightsChanged() const;
  bool bookmarkMarkChanged();

  // The page during the layout, then the finished chapter. Returns the draws after the first.
  int openChapter() {
    drawVerticalClippingHighlights(verticalSection->page, 0, 0);
    verticalSection->building = false;
    verticalSection->pageCount = 12;
    assert(keepEarlyPage(/*stillBuilding=*/false));
    return repaints;
  }
};
""" + methods + r"""
int main() {
  {
    EpubReaderActivity a;  // the highlight is drawn at once, and once
    assert(a.openChapter() == 0);
    assert(a.clippings_.drawn == 1 && a.shownHighlights_ == 7);
  }
  {
    EpubReaderActivity a;  // one that needs the page count is added later
    a.clippings_.early = 0;
    assert(a.openChapter() == 1);
    assert(a.snapshotsDropped == 1);  // it holds the page without the highlight
  }
  {
    EpubReaderActivity a;  // not under a page turn: once the page rests
    a.clippings_.early = 0;
    a.yield_.turn = true;
    assert(a.openChapter() == 0 && a.marksOwed_);
  }
  {
    EpubReaderActivity a;  // nor under an open panel
    a.onBookmark = true;
    a.panel_.open = true;
    assert(a.openChapter() == 0 && a.marksOwed_);
  }
  {
    EpubReaderActivity a;  // the bookmark mark
    a.onBookmark = true;
    assert(a.openChapter() == 1);
  }
  {
    EpubReaderActivity a;  // nothing to show
    CLIPPINGS.any = false;
    assert(a.openChapter() == 0 && a.clippings_.drawn == 0);
  }
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "early_page.cpp"
    executable = Path(directory) / "early_page"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Highlights of a page drawn during the layout: checks passed")
