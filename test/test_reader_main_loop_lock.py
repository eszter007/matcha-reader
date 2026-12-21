"""Run with python3 test/test_reader_main_loop_lock.py (requires a host C++ compiler).

Compiles reader methods that run on the main loop against stand-ins that fail when the chapter,
its footnote lists, the TOC or the page totals are read without the render lock, or the page's
links without their own mutex. The render task replaces, builds and draws the chapter, fills the
lists and reads the totals while it holds that lock, and refills the links under the links mutex.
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


methods = "".join(
    method(start)
    for start in (
        "void EpubReaderActivity::openReaderMenu()",
        "void EpubReaderActivity::updateBookTotals(",
        "void EpubReaderActivity::stepCharCount()",
        "ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const",
        "bool EpubReaderActivity::handlePageTap(",
        "PageRest EpubReaderActivity::pageRest() const",
        "bool EpubReaderActivity::skipPages(",
        "bool EpubReaderActivity::pageTurn(",
        "bool EpubReaderActivity::refreshSectionFootnotesIfBuilt()",
        "void EpubReaderActivity::openFootnotesPanel()",
        "int EpubReaderActivity::currentTocIndex() const",
    )
)

harness = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#define LOG_ERR(...) ((void)0)

int locks = 0;          // render locks held by the test's only task
bool renderBusy = false;  // a Try or TryFor lock fails while set
struct Activity {};
struct RenderLock {
  struct Try {};
  struct TryFor {
    unsigned long ms;
  };
  bool owned = false;
  RenderLock() : owned(true) { ++locks; }
  explicit RenderLock(Activity&) : RenderLock() {}
  explicit RenderLock(Try) : owned(!renderBusy) { locks += owned; }
  explicit RenderLock(TryFor) : owned(!renderBusy) { locks += owned; }
  ~RenderLock() { unlock(); }
  bool held() const { return owned; }
  void unlock() {
    if (owned) --locks;
    owned = false;
  }
};
void needLock() { assert(locks > 0); }
int linkLocks = 0;  // holders of the page links mutex
struct StaticMutex {
  void lock() { ++linkLocks; }
  void unlock() { --linkLocks; }
} pageLinksMutex;
unsigned long millis() { return 1000; }
namespace bleturner {
void acknowledgeLinkNote() {}
}  // namespace bleturner
constexpr size_t FOOTNOTE_HREF_LEN = 64;
constexpr int NO_IMAGE_REFINE = -1;

template <typename T, typename... A>
std::unique_ptr<T> makeUniqueNoThrow(A&&... a) {
  return std::make_unique<T>(std::forward<A>(a)...);
}
constexpr size_t RENDER_MIN_FREE_HEAP = 0;
struct EspStub {
  size_t getMaxAllocHeap() const { return 1 << 20; }
  size_t getFreeHeap() const { return 1 << 20; }
} ESP;
struct FootnoteEntry {
  char number[8] = "1";
  std::string href = "notes.xhtml#a";
};
using SectionNotes = std::vector<std::pair<uint16_t, FootnoteEntry>>;
bool inputHeld() { return false; }
struct {
  int orientation = 0;
  bool touchReaderControls = true;
} SETTINGS;
struct {
  bool hasClippings() const { return false; }
} CLIPPINGS;
struct DictIndex {
  static bool isAvailable() { return true; }
};
namespace haptic_feedback {
void touchAction() {}
}  // namespace haptic_feedback

struct ScreenshotInfo {
  enum class ReaderType { None, Epub };
  ReaderType readerType = ReaderType::None;
  char title[64] = {};
  int spineIndex = 0;
  int currentPage = 0;
  int totalPages = 0;
  int progressPercent = 0;
  int endProgressPercent = 0;
};
struct ChapterPosition {
  int page = 0;
  int totalPages = 0;
  bool hasTotal() const { return totalPages > 0; }
  int displayPage() const { return page + 1; }
};
struct PageLink {
  char href[FOOTNOTE_HREF_LEN] = "notes.xhtml#a";
};
namespace EpubReaderUtils {
const PageLink* linkAtPoint(const std::vector<PageLink>& links, int, int, int, int) {
  assert(linkLocks > 0);
  return links.empty() ? nullptr : &links[0];
}
}  // namespace EpubReaderUtils
namespace ReaderUtils {
bool isInTouchMenuZone(int, int, int) { return false; }
}  // namespace ReaderUtils

struct Chapter {
  uint32_t readableChars = 120;
  int currentPage = 2;
  int footnoteReads = 0;
  bool isBuilding() const {
    needLock();
    return false;
  }
  bool loadSectionFootnotes(SectionNotes& out) {
    needLock();
    ++footnoteReads;
    out.assign(2, {uint16_t{3}, FootnoteEntry{}});
    return true;
  }
  void findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const {
    needLock();
    pages.assign(anchors.size(), 2);
  }
  bool mayHaveMorePages() const {
    needLock();
    return false;
  }
};
struct VerticalPage {};
struct PageTextExtractor {
  static std::string fromVerticalPage(const VerticalPage&) { return "x"; }
};
struct TocItem {
  int spineIndex = 1;
  std::string anchor;
};
struct Epub {
  std::string getTitle() const { return "Book"; }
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
    return {1, i == 1 ? "part2" : ""};
  }
  size_t getBookSize() const { return 1000; }
  int getSpineItemsCount() const { return 3; }
  float calculateProgress(int, float f) const { return f; }
};
struct VerticalLoad {
  bool loading() const { return false; }
  bool dropped() const { return false; }
  int page() const { return 0; }
  template <typename F>
  bool turnForward(F&&) {
    return false;
  }
};
struct PlaceToOpen {
  static PlaceToOpen atLastPage() { return {}; }
  void forgetLayout() { needLock(); }
};
struct BookPageTotals {
  struct Key {
    int spine = 0;
    int livePages = 0;
    int liveTotal = 0;
    bool vertical = false;
    bool building = false;
    bool wantChars = false;
  };
  struct Source {
    template <typename... A>
    Source(A&&...) {}
  };
  int updates = 0;
  bool upToDate(const Key&) const {
    needLock();
    return false;
  }
  void update(const Key&, const Source&) {
    needLock();
    ++updates;
  }
  bool known() const {
    needLock();
    return true;
  }
  float bookPercent(int) const {
    needLock();
    return 50.0f;
  }
  int chapterPage(int page) const {
    needLock();
    return page;
  }
  int chapterPages(int pages) const {
    needLock();
    return pages;
  }
};
struct ReaderRenderSpec {};
template <typename T>
struct CallRef {
  template <typename F>
  explicit CallRef(F&) {}
};
struct PageRest {
  bool layingOut = false;
  bool overlayOpen = false;
  unsigned long lastRenderMs = 0;
};
struct IdleWork {
  int counts() const { return 0; }
  bool takeCharCountsChanged() const { return false; }
  bool charCountsLoaded() const { return true; }
  bool loadCharCounts(const Epub&) { return true; }
  uint32_t charCount = 0;
  void setCharCount(int, uint32_t chars) { charCount = chars; }
  bool stepCharCount(const PageRest&, const std::shared_ptr<Epub>&, size_t, bool (*)()) {
    assert(locks == 0);  // counting reads files: not under the lock
    return false;
  }
};
struct BookSettings {
  bool mayBeVertical() const { return true; }
};
struct Places {
  void formatJumpBackTarget(char* out, size_t size) const { snprintf(out, size, "%s", ""); }
  bool hasJumpOrigin() const { return false; }
  std::vector<std::string> recentPageLabels(const Epub*) const { return {}; }
};
struct Bookmarks {
  bool empty() const { return true; }
};
struct MenuResult {
  int orientation = 0;
  int pageTurnOption = 0;
  int languageOverride = 0;
  int verticalOverride = 0;
  int furiganaOverride = 0;
  int recentPageIndex = 0;
  int action = 0;
};
struct FootnoteResult {
  std::string href;
};
struct ActivityResult {
  bool isCancelled = true;
  std::variant<MenuResult, FootnoteResult> data;
};
struct EpubReaderFootnotesActivity {
  int start;
  EpubReaderFootnotesActivity(int, const auto&, const std::vector<FootnoteEntry>&, const Epub*, int, int start)
      : start(start) {}
  void setPageTurnReversed(bool) {}
};
struct EpubReaderMenuActivity {
  enum class MenuAction { NONE };
  bool hasFootnotes = false;
  int currentPage = 0;
  template <typename... A>
  EpubReaderMenuActivity(int, const auto&, std::string, int page, int, int, int, bool footnotes, A&&...)
      : hasFootnotes(footnotes), currentPage(page) {}
};
struct ReaderToolbarUi {
  explicit ReaderToolbarUi(int) {}
  void begin() {}
};
enum class Overlay { None, Toolbar };
struct Cursor {
  void reopenToolbar(bool) {}
};
struct MappedInput {
  bool hasTouch() const { return true; }
  bool wasScreenTapped(int& x, int& y) const {
    x = 10;
    y = 20;
    return true;
  }
};

struct EpubReaderActivity : Activity {
  int renderer = 0;
  MappedInput mappedInput;
  int currentSpineIndex = 1;
  int pendingManualTurn = 0;
  int pendingRecentPageIndex = 0;
  bool shownPageHasImages_ = false;
  uint16_t lastViewportWidth = 480;
  uint16_t lastViewportHeight = 800;
  int currentPageLinkMarginLeft = 0;
  int currentPageLinkMarginTop = 0;
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  std::unique_ptr<Chapter> section = std::make_unique<Chapter>();
  struct VerticalSection {
    int currentPage = 0;
    const VerticalPage* getPage() const {
      needLock();
      return nullptr;
    }
    void requestBuildNotice() {}
    void requestPageDuringBuild(int) {}
    bool loadSectionFootnotes(SectionNotes&) {
      needLock();
      return false;
    }
    void findAnchorPages(const std::vector<std::string>&, std::vector<int>&) const { needLock(); }
  };
  std::unique_ptr<VerticalSection> verticalSection;
  std::unique_ptr<ReaderToolbarUi> toolbarUi;
  Overlay overlay = Overlay::None;
  Cursor cursor_;
  VerticalLoad verticalLoad_;
  mutable BookPageTotals bookTotals_;
  IdleWork idleWork_;
  BookSettings bookSettings_;
  Places places_;
  Bookmarks bookmarks_;
  std::vector<PageLink> currentPageLinks;
  SectionNotes sectionFootnotes;
  std::vector<FootnoteEntry> currentPageFootnotes;
  std::vector<FootnoteEntry> footnotePanelEntries;
  int panelStart = -1;
  unsigned long lastRenderCompleteMs = 0;
  unsigned long lastPageTurnTime = 0;
  PlaceToOpen placeToOpen;
  std::atomic<bool> lastTurnForward_{false};
  std::atomic<uint32_t> imageWarmInputStamp_{0};
  std::atomic<int> pendingImageRefine_{0};
  std::atomic<int> requestedImageRefine_{0};
  int movedTo = -1;
  std::unique_ptr<EpubReaderMenuActivity> menu;
  std::string followedHref;

  Chapter* chapter() const {
    needLock();
    return section.get();
  }
  int builtPageCount(int) const {
    needLock();
    return 4;
  }
  int shownPage(int) const {
    needLock();
    return section->currentPage;
  }
  int chapterPageTotal(int) const {
    needLock();
    return 4;
  }
  struct SectionPageSpan {
    int page;
    int count;
  };
  SectionPageSpan sectionPageSpan() const {
    needLock();
    return {2, 4};
  }
  ChapterPosition chapterPosition() const {
    needLock();
    return {1, 4};
  }
  bool chapterLaidOut() const {
    needLock();
    return true;
  }
  int bookPercentFor(const ChapterPosition&) const { return 25; }
  bool isAtEndOfBook() const { return false; }
  int shownBookPercent(float percent) const { return static_cast<int>(percent); }
  std::string horizontalPageText() {
    needLock();
    return "text";
  }
  void requestVerticalBuildNotice() {}
  bool usesToolbarMenu() const { return false; }
  void discardOverlayPage() {}
  void requestUpdate() {}
  bool useVerticalText() const { return false; }
  bool useFurigana() const { return false; }
  bool hideGenericLookup() const { return false; }
  bool wantCharCounts() const { return true; }
  void onReturnFromEndOfBook() {}
  void rememberJumpOrigin() { needLock(); }
  void moveTo(int spine, PlaceToOpen = {}) {
    needLock();
    movedTo = spine;
  }
  ReaderRenderSpec readerSpec(uint16_t, uint16_t) const { return {}; }
  void applyOrientation(int) {}
  void toggleAutoPageTurn(int) {}
  void applyLanguageOverride(int) {}
  void applyVerticalFuriganaOverride(int, int) {}
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction) {}
  template <typename F>
  void startActivityForResult(std::unique_ptr<EpubReaderMenuActivity> activity, F&&) {
    assert(locks == 0);  // a pushed screen is not started under the lock
    menu = std::move(activity);
  }
  template <typename F>
  void startActivityForResult(std::unique_ptr<EpubReaderFootnotesActivity> activity, F&&) {
    assert(locks == 0);
    panelStart = activity->start;
  }
  bool useReversedPageTurn() const { return false; }
  void navigateToHref(const std::string& href, bool) {
    assert(locks == 0);  // it takes the lock itself, and may push a screen
    followedHref = href;
  }
  bool textAtPoint(int, int, int, bool*) { return false; }
  void openDictionaryWordSelect(bool, int, int) {}

  void openReaderMenu();
  void updateBookTotals(uint16_t viewportWidth, uint16_t viewportHeight) const;
  void stepCharCount();
  ScreenshotInfo getScreenshotInfo() const;
  bool handlePageTap(bool atEndOfBook, bool tapLooksUp, bool& tapUnanswered);
  PageRest pageRest() const;
  bool skipPages(int amount);
  bool pageTurn(bool isForwardTurn);
  bool refreshSectionFootnotesIfBuilt();
  void openFootnotesPanel();
  int currentTocIndex() const;
};
""" + methods + r"""
int main() {
  {
    EpubReaderActivity a;
    a.openReaderMenu();
    assert(a.menu && a.menu->hasFootnotes && a.menu->currentPage == 2 && a.bookTotals_.updates == 1);
    assert(locks == 0);
  }
  {
    EpubReaderActivity a;  // also called from the percent jump and the bookmark list
    a.updateBookTotals(480, 800);
    assert(a.bookTotals_.updates == 1 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.stepCharCount();
    assert(a.idleWork_.charCount == 120 && locks == 0);
    renderBusy = true;  // a drawing page pauses counting
    EpubReaderActivity busy;
    busy.stepCharCount();
    assert(busy.idleWork_.charCount == 0 && locks == 0);
    renderBusy = false;
  }
  {
    EpubReaderActivity a;
    const ScreenshotInfo info = a.getScreenshotInfo();
    assert(info.currentPage == 2 && info.totalPages == 4 && info.progressPercent == 25 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.currentPageLinks.resize(1);
    bool unanswered = false;
    assert(a.handlePageTap(false, true, unanswered));
    assert(a.followedHref == "notes.xhtml#a" && !unanswered && linkLocks == 0);
    renderBusy = true;  // a drawing page does not hold up a link tap
    EpubReaderActivity busy;
    busy.currentPageLinks.resize(1);
    assert(busy.handlePageTap(false, true, unanswered));
    assert(busy.followedHref == "notes.xhtml#a" && locks == 0);
    renderBusy = false;
  }
  {
    EpubReaderActivity a;
    assert(!a.pageRest().layingOut && locks == 0);
    renderBusy = true;  // a page being drawn is not at rest
    assert(a.pageRest().layingOut && locks == 0);
    renderBusy = false;
  }
  {
    EpubReaderActivity a;
    assert(a.skipPages(-1) && a.section->currentPage == 0 && locks == 0);
    assert(a.skipPages(1) && a.movedTo == 2 && locks == 0);
  }
  {
    EpubReaderActivity a;
    assert(a.pageTurn(true) && a.section->currentPage == 3 && locks == 0);
    assert(a.pageTurn(true) && a.movedTo == 2 && locks == 0);
    a.section->currentPage = 0;
    assert(a.pageTurn(false) && a.movedTo == 0 && locks == 0);
  }
  {
    EpubReaderActivity a;
    assert(a.refreshSectionFootnotesIfBuilt());
    assert(a.sectionFootnotes.size() == 2 && a.section->footnoteReads == 1 && locks == 0);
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
    cpp = Path(directory) / "main_loop_lock.cpp"
    executable = Path(directory) / "main_loop_lock"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Reader main loop lock checks passed")
