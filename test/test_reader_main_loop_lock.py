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
SOURCE = "\n".join(
    path.read_text() for path in sorted((ROOT / "src/activities/reader").glob("EpubReaderActivity*.cpp"))
)
LINKS = (ROOT / "src/activities/reader/ReaderPageLinks.cpp").read_text()
HEADER = (ROOT / "src/activities/reader/EpubReaderActivity.h").read_text()
QUEUED_TURNS = ROOT / "src/activities/reader/QueuedTurns.h"
PANEL_STATE = ROOT / "src/activities/reader/ReaderPanelState.h"
EARLY_PAGE = ROOT / "src/activities/reader/EarlyPage.h"
THREAD_SAFETY = ROOT / "src/ThreadSafety.h"
TAP_ZONES = ROOT / "src/util/TapZones.h"


def method(start, source=SOURCE):
    """The definition that begins with `start`, up to its closing brace at column 0."""
    at = source.index(start)
    return source[at : source.index("\n}\n", at) + 3]


def menu_case(action):
    """One case of onReaderMenuConfirm(), wrapped in a method of its own."""
    at = SOURCE.index(f"    case EpubReaderMenuActivity::MenuAction::{action}: {{")
    end = SOURCE.index("\n      break;\n    }\n", at) + len("\n      break;\n    }\n")
    return (
        f"void EpubReaderActivity::menuCase{action}() {{\n"
        "  switch (EpubReaderMenuActivity::MenuAction::" + action + ") {\n"
        + SOURCE[at:end]
        + "    default:\n      break;\n  }\n}\n"
    )


methods = "".join(
    method(start)
    for start in (
        "void EpubReaderActivity::openReaderMenu()",
        "std::string EpubReaderActivity::currentPageText()",
        "void EpubReaderActivity::updateBookTotals(",
        "void EpubReaderActivity::stepCharCount()",
        "ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const",
        "bool EpubReaderActivity::followTappedLink(",
        "bool EpubReaderActivity::handlePageTap(",
        "PageRest EpubReaderActivity::pageRest() const",
        "void EpubReaderActivity::playQueuedTurns(",
        "bool EpubReaderActivity::skipPages(",
        "void EpubReaderActivity::placeFinishedChapter()",
        "bool EpubReaderActivity::turnWhileLoading(",
        "bool EpubReaderActivity::pageTurn(",
        "void EpubReaderActivity::handleVerticalPageReadFailure()",
        "void EpubReaderActivity::handleHorizontalPageReadFailure(",
        "bool EpubReaderActivity::suspendSectionBuild()",
        "bool EpubReaderActivity::refreshSectionFootnotesIfBuilt()",
        "bool EpubReaderActivity::openFootnotesPanel(",
        "int EpubReaderActivity::currentTocIndex() const",
        "bool EpubReaderActivity::stepImageRefine()",
        "void EpubReaderActivity::stepVerticalBuild()",
        "bool EpubReaderActivity::runBackgroundWork()",
        "void EpubReaderActivity::applyProgressChange(",
        "void EpubReaderActivity::navigateToHref(",
        "bool EpubReaderActivity::addBookmark()",
        "void EpubReaderActivity::loadCachedBookmarks()",
        "void EpubReaderActivity::updateBookmarkFlag()",
    )
) + menu_case("GO_TO_PERCENT")
methods += HEADER[HEADER.index("  void requestChapterReload() {") : HEADER.index("  void dropVerticalSection() NEEDS_RENDER_LOCK {")].replace(
    "  void requestChapterReload()", "void EpubReaderActivity::requestChapterReload()"
)
methods += method("bool ReaderPageLinks::hrefAt(", LINKS) + method("int ReaderPageLinks::buildPanelList(", LINKS)

harness = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include QUEUED_TURNS_H
#include PANEL_STATE_H
#include TAP_ZONES_H
#include EARLY_PAGE_H
#include THREAD_SAFETY_H
#define LOG_ERR(...) ((void)0)
template <typename... A>
void logArgs(const A&...) {}
#define LOG_DBG(tag, format, ...) logArgs(__VA_ARGS__)

int locks = 0;          // render locks held by the test's only task
bool renderBusy = false;  // a Try or TryFor lock fails while set
int waits = 0;            // blocking locks taken while set
bool playingQueued = false;  // playQueuedTurns() turns pages under its own lock
// What the render task does while a blocking lock waits for it; runs once.
std::function<void()> renderBeforeLock;
struct Activity {};
struct RenderLock {
  struct Try {};
  struct TryFor {
    unsigned long ms;
  };
  bool nested = locks > 0;  // already held by this task: succeeds, and the outer lock releases it
  bool owned = false;
  RenderLock() : owned(!nested) {
    if (owned && renderBeforeLock) std::exchange(renderBeforeLock, nullptr)();
    locks += owned;
    waits += owned && renderBusy;
  }
  explicit RenderLock(Activity&) : RenderLock() {}
  explicit RenderLock(Try) : owned(!nested && !renderBusy) { locks += owned; }
  explicit RenderLock(TryFor) : owned(!nested && !renderBusy) { locks += owned; }
  ~RenderLock() { unlock(); }
  bool held() const { return owned || nested; }
  static bool peek() { return renderBusy; }
  void unlock() {
    if (owned) --locks;
    owned = false;
    nested = false;
  }
};
void needLock() { assert(locks > 0); }
int linkLocks = 0;  // holders of the page links mutex
struct StaticMutex {
  void lock() { ++linkLocks; }
  void unlock() { --linkLocks; }
} linksMutex;
using LinksLock = std::lock_guard<StaticMutex>;
constexpr size_t HEADROOM = 0;
unsigned long millis() { return 1000; }
namespace bleturner {
void acknowledgeLinkNote() {}
}  // namespace bleturner
constexpr size_t FOOTNOTE_HREF_LEN = 64;
struct ReaderImagePage {
  static constexpr uint32_t NONE = UINT32_MAX;
  uint32_t queuedKey = NONE;
  uint32_t requestedKey = NONE;
  uint32_t queued() const { return queuedKey; }
  bool requestQueued(uint32_t key) {
    queuedKey = NONE;
    requestedKey = key;
    return true;
  }
  void cancel() { queuedKey = requestedKey = NONE; }
};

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
  bool note = false;
};
const PageLink* linkAtPoint(const std::vector<PageLink>& links, int, int, int, int) {
  assert(linkLocks > 0);
  return links.empty() ? nullptr : &links[0];
}
namespace ReaderUtils {
template <typename R, typename I>
tap_zones::Action tappedZoneAction(const R&, I&, bool) {
  return tap_zones::Action::None;
}
bool inputHeld() { return false; }
}  // namespace ReaderUtils

struct Chapter {
  uint32_t readableChars = 120;
  int currentPage = 2;
  mutable int footnoteReads = 0;
  bool isPartial() const { return false; }
  void abandonBuild(bool) {}
  void clearCache() {}
  bool suspendBuild() { return false; }  // the commit failed: no pages are left
  bool isBuilding() const {
    needLock();
    return false;
  }
  bool loadSectionFootnotes(SectionNotes& out) const {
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
  int pageCount = 4;
  std::optional<int> getPageForSavedText(uint32_t, int) const {
    needLock();
    return 1;
  }
  std::string getTextFromSectionFile() {
    needLock();
    return "text";
  }
};
using PagedChapter = Chapter;
struct ReaderPageLinks {
  std::vector<PageLink> links;
  int linkMarginLeft = 0;
  int linkMarginTop = 0;
  SectionNotes chapterNotes;
  std::vector<FootnoteEntry> pageNotes;
  std::vector<FootnoteEntry> panelNotes;
  void loadChapterNotes(const PagedChapter& chapter) { chapter.loadSectionFootnotes(chapterNotes); }
  size_t chapterNoteCount() const {
    needLock();
    return chapterNotes.size();
  }
  bool hasNotes() const {
    needLock();
    return !chapterNotes.empty();
  }
  const std::vector<FootnoteEntry>& panelList() const { return panelNotes; }
  bool hrefAt(int x, int y, char (&out)[FOOTNOTE_HREF_LEN], bool& note) const;
  int buildPanelList(int shownPage, const char* href = nullptr);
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
  std::string getPath() const { return "/book.epub"; }
  int resolveHrefToSpineIndex(const std::string&) const {
    assert(locks == 0 && linkLocks == 0);  // reads the book: not under either lock
    return 2;
  }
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
  bool isLoading = false;
  int shown = 0;
  int asked = -1;  // the page a turn asked the layout for
  bool loading() const { return isLoading; }
  bool isFinished = false;
  bool finished() const { return isFinished; }
  bool takeFinished() { return std::exchange(isFinished, false); }
  bool dropped() const { return false; }
  int page() const { return shown; }
  template <typename F>
  bool whileLoading(F&& use) {
    if (isLoading) use();
    return isLoading;
  }
  template <typename F>
  bool turnForward(F&& request) {
    asked = shown + 1;
    request(asked);
    return true;
  }
};
struct PlaceToOpen {
  static PlaceToOpen atLastPage() { return {}; }
  static PlaceToOpen atLink(std::string) { return {}; }
  static PlaceToOpen atPage(int) { return {}; }
  static PlaceToOpen atText(uint32_t, int, int) { return {}; }
  int page_ = 0;
  int page() const { return page_; }
  int buildTarget() const { return page_; }
  std::optional<uint32_t> text() const { return std::nullopt; }
  int total() const { return 0; }
  void forgetLayout() { needLock(); }
  void setPage(int) {}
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
  bool lastedFor(unsigned long, unsigned long) const { return !layingOut && !overlayOpen; }
};
struct WordSelectionScan {};
struct PageSource {
  void* ctx;
  bool (*fill)(void*, int, WordSelectionScan&);
};
struct IdleWork {
  int scannedPage = -1;
  void stepSpxBuild(const PageRest&, const Epub*, bool) {}
  void stepLookupScan(const PageRest&, const Epub*, bool, int, int page, const PageSource&) {
    assert(locks == 0);  // reads files: not under the lock
    scannedPage = page;
  }
  void stepDictionaryIndexing(const PageRest&, int) {}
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
  bool isCjk() const { return true; }
  int language() const { return 0; }
};
struct Places {
  struct Link {
    int spineIndex = 0;
    int page = 0;
    std::optional<uint32_t> text;
  };
  Link pushed;
  void pushLink(const Link& link) {
    needLock();  // the page is the render task's
    pushed = link;
  }
  void formatJumpBackTarget(char* out, size_t size) const { snprintf(out, size, "%s", ""); }
  bool hasJumpOrigin() const { return false; }
  std::vector<std::string> recentPageLabels(const Epub*) const { return {}; }
};
struct BookmarkEntry {
  float percentage = 0.0f;
  std::string xpath;
  std::string summary;
  int computedSpineIndex = 0;
  int computedChapterPageCount = 0;
  int computedChapterProgress = 0;
  uint32_t visibleTextOffset = 0;
  bool hasVisibleTextOffset = false;
};
struct BookmarkMatch {
  const void* ctx;
  bool (*matches)(const void*, const BookmarkEntry&);
};
struct Clippings {
  bool shown = false;
  bool messageVisible() const { return shown; }
};
struct Bookmarks {
  std::vector<BookmarkEntry> list;
  bool messageVisible() const { return false; }
  int flagUpdates = 0;
  bool empty() const { return list.empty(); }
  std::vector<BookmarkEntry>& entries() { return list; }
  void clear() { list.clear(); }
  void load(const std::string&) {
    assert(locks == 0);  // reads the SD card
    list.resize(1);
  }
  void clearPageFlag() {}
  void updatePageFlag(const BookmarkMatch&) { ++flagUpdates; }
  bool readyToChange(const std::string&, const BookmarkMatch*) { return true; }
  bool removeMatching(const BookmarkMatch&) { return false; }
  void add(const BookmarkEntry& entry) { list.push_back(entry); }
  bool save(const std::string&, const BookmarkMatch&) {
    assert(locks == 0);  // writes the SD card
    return true;
  }
};
struct ProgressRange {
  float start;
  float end;
};
ProgressRange getPageProgressRange(const std::shared_ptr<Epub>&, int, int, int) {
  assert(locks == 0);  // can read the book
  return {0.0f, 1.0f};
}
struct BookmarkedPage {
  int spineIndex;
  int page;
  int pageCount;
  ProgressRange pageRange;
};
bool bookmarkMatchesProgress(const void*, const BookmarkEntry&) { return false; }
namespace BookmarkUtil {
std::string sanitizeBookmarkSummary(const std::string& text) { return text; }
}  // namespace BookmarkUtil
struct CrossPointPosition {
  int spineIndex = 0;
  int pageNumber = 0;
};
struct KoPosition {
  std::string xpath;
  float percentage = 0.0f;
};
struct SavedProgressPosition {
  float percentage = 0.0f;
  std::string xpath;
};
namespace ProgressMapper {
CrossPointPosition toCrossPoint(const std::shared_ptr<Epub>&, const KoPosition&, int, int, int) {
  assert(locks == 0);  // reads the book
  return {0, 1};
}
SavedProgressPosition toSavedProgress(const std::shared_ptr<Epub>&, const CrossPointPosition&) { return {}; }
}  // namespace ProgressMapper
struct ProgressChangeResult {
  int spineIndex = 0;
  int page = 0;
  int totalPages = 0;
  std::string xpath;
  float percentage = 0.0f;
  bool hasSavedProgress = false;
  bool hasVisibleTextOffset = false;
  uint32_t visibleTextOffset = 0;
};
struct SavedVerticalTextCheck {
  static constexpr unsigned long REST_MS = 1500;
};
struct PercentResult {
  int percent = 0;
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
  std::variant<MenuResult, FootnoteResult, PercentResult> data;
};
struct EpubReaderPercentSelectionActivity {
  int initialPercent;
  EpubReaderPercentSelectionActivity(int, const auto&, int percent, bool) : initialPercent(percent) {}
};
struct EpubReaderFootnotesActivity {
  int start;
  EpubReaderFootnotesActivity(int, const auto&, const std::vector<FootnoteEntry>&, const Epub*, int, int start)
      : start(start) {}
  void setPageTurnReversed(bool) {}
};
struct EpubReaderMenuActivity {
  enum class MenuAction { NONE, GO_TO_PERCENT };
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
using Overlay = ReaderPanelState::Panel;
struct Cursor {
  void reopenToolbar(bool) {}
};
struct MappedInput {
  bool hasTouch() const { return true; }
  bool wasAnyPressed() const { return false; }
  bool wasAnyReleased() const { return false; }
  bool wasScreenTapped(int& x, int& y) const {
    x = 10;
    y = 20;
    return true;
  }
};

struct Renderer {
  uint32_t frameBufferLoanCount() const { return 0; }
  operator int() const { return 0; }
};
struct SavedText {
  int steps = 0;
  bool done(int) const { return steps >= 2; }
  template <typename S>
  void step(const S&, int, const std::string&, std::vector<BookmarkEntry>&) {
    needLock();  // reads the chapter (it then reads its own file)
    ++steps;
  }
};

namespace EpubReaderUtils {
int shownBookPercent(float percent) { return static_cast<int>(percent); }
}  // namespace EpubReaderUtils

bool endOfBookReplacer = false;

struct EpubReaderActivity : Activity {
  bool bookFinished = false;
  int handedOver = 0;
  bool endOfBookTakenOver(uint32_t = 1) {
    if (!atEnd || !endOfBookReplacer) return false;
    return ++handedOver > 0;
  }
  Renderer renderer;
  MappedInput mappedInput;
  int currentSpineIndex = 1;
  int8_t pendingManualTurn = 0;
  bool pendingManualTurnTouch = false;
  int turnsNoted = 0;
  uint32_t pagesNoted = 0;
  void notePageTurn(bool, bool succeeded, uint32_t pages = 1) {
    turnsNoted += succeeded;
    pagesNoted += succeeded ? pages : 0;
  }
  int pendingRecentPageIndex = 0;
  bool shownPageHasImages_ = false;
  uint16_t lastViewportWidth = 480;
  uint16_t lastViewportHeight = 800;
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  std::unique_ptr<Chapter> section = std::make_unique<Chapter>();
  struct VerticalSection {
    int currentPage = 0;
    const VerticalPage* getPage() const {
      needLock();
      return nullptr;
    }
    bool lastReadHeapRefused() const { return false; }
    bool buildBroken() const { return false; }
    void clearCache() {}
    int notices = 0;
    void requestBuildNotice() { ++notices; }
    void requestPageDuringBuild(int) {}
    void findAnchorPages(const std::vector<std::string>&, std::vector<int>&) const { needLock(); }
    int pageCount = 4;
    int pendingPageRequest() const { return -1; }
    bool buildNoticePending() const { return false; }
    bool isBuilding() const {
      needLock();
      return false;
    }
    std::optional<int> getPageForSavedText(uint32_t, int) const {
      needLock();
      return 1;
    }
  };
  std::unique_ptr<VerticalSection> verticalSection;
  bool chapterSeen() const { return section || verticalSection; }
  bool verticalChapterSeen() const { return verticalSection != nullptr; }
  template <typename F>
  bool withLoadingChapter(F&& use) {
    return verticalLoad_.whileLoading([&] {
      if (verticalSection) use(*verticalSection);
    });
  }
  std::unique_ptr<ReaderToolbarUi> toolbarUi;
  ReaderPanelState panel_;
  Cursor cursor_;
  VerticalLoad verticalLoad_;
  mutable BookPageTotals bookTotals_;
  IdleWork idleWork_;
  BookSettings bookSettings_;
  Places places_;
  Bookmarks bookmarks_;
  Clippings clippings_;
  bool showFontDamagedMessage = false;
  ReaderPageLinks pageLinks_;
  int panelStart = -1;
  int percentStart = -1;
  unsigned long lastRenderCompleteMs = 0;
  struct {
    void noteTurn() {}
    bool due() const { return false; }
  } autoTurn;
  PlaceToOpen placeToOpen;
  std::atomic<bool> lastTurnForward_{false};
  struct {
    int inputs = 0;
    void inputArrived() {
      assert(locks == 0 || playingQueued);  // stops the work that holds the lock this task is about to wait for
      ++inputs;
    }
  } yield_;
  ReaderImagePage imagePage_;
  uint32_t imageRefineKey(int page) const { return (static_cast<uint32_t>(currentSpineIndex) << 16) | page; }
  bool pageBufferStale = false;
  bool textSettingsDirty = false;
  SavedText savedVerticalText_;
  int pagesUntilFullRefresh = 1;
  EarlyPage earlyPage_;
  bool bookmarkMarkChanged() {
    needLock();
    return false;
  }
  bool verticalHighlightsChanged() const {
    needLock();
    return true;
  }
  int movedTo = -1;
  std::unique_ptr<EpubReaderMenuActivity> menu;

  Chapter* chapter() const {
    needLock();
    return section.get();
  }
  int builtPageCount(int fallback) const {
    needLock();
    if (verticalSection) return verticalSection->pageCount;
    return section ? section->pageCount : fallback;
  }
  int shownPage(int fallback) const {
    needLock();
    if (verticalSection) return verticalSection->currentPage;
    return section ? section->currentPage : fallback;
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
  bool atEnd = false;
  bool isAtEndOfBook() const { return atEnd; }
  void requestVerticalBuildNotice() {}
  bool usesToolbarMenu() const { return false; }
  void discardOverlayPage() {}
  void requestUpdate() {}
  bool useVerticalText() const { return false; }
  bool useFurigana() const { return false; }
  bool hideGenericLookup() const { return false; }
  bool wantCharCounts() const { return true; }
  void onReturnFromEndOfBook() {}
  void rememberJumpOrigin() {}  // takes the lock itself
  void stepRemote() {}
  bool stepOrientation() { return false; }
  void stepGlyphPrewarm() {}
  void stepPartialExtension() {}
  void stepSectionBuild() {}
  void stepParkedBuild() {}
  void tickVerticalBuild() {}
  bool canSaveTextSettings() const { return true; }
  void saveTextSettingsIfDirty() {}
  static bool fillLookupScan(void*, int, WordSelectionScan&) { return true; }
  // These take the lock themselves.
  CrossPointPosition getCurrentPosition() const { return {}; }
  std::optional<uint32_t> visibleOffsetForPage(int) const { return 7; }
  bool keepTextForOldPages(int) {
    needLock();
    return false;
  }
  void jumpToPercent(int) {}
  template <typename F>
  void startActivityForResult(std::unique_ptr<EpubReaderPercentSelectionActivity> activity, F&&) {
    assert(locks == 0);
    percentStart = activity->initialPercent;
  }
  int failedVerticalSpineIndex = -1;
  int failedSectionSpineIndex = -1;
  void placeFinishedChapter();
  void placeVerticalPage() {
    needLock();
    chapter()->currentPage = placeToOpen.page();
  }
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
  void showLowMemory() {}
  bool textAtPoint(int, int, int, bool*) { return false; }
  void openDictionaryWordSelect(bool, int, int) {}

  void openReaderMenu();
  std::string currentPageText();
  void updateBookTotals(uint16_t viewportWidth, uint16_t viewportHeight) const;
  void stepCharCount();
  ScreenshotInfo getScreenshotInfo() const;
  bool handleTapZone(tap_zones::Action) { return false; }
  bool followTappedLink();
  bool handlePageTap(bool atEndOfBook, bool tapLooksUp, bool rtlBook, bool& tapUnanswered);
  PageRest pageRest() const;
  void playQueuedTurns(bool buildServingTurns);
  bool skipPages(int amount);
  bool pageTurn(bool isForwardTurn);
  void handleVerticalPageReadFailure();
  void handleHorizontalPageReadFailure(bool lowHeap);
  bool suspendSectionBuild();
  void requestChapterReload();
  // The page stays unreadable, so the chapter is laid out again.
  bool keepChapterAfterFailedRead(bool, bool) { return false; }
  void keepVerticalPage(int) {}
  void dropVerticalSection() { verticalSection.reset(); }
  void showPendingSyncSaveError() {}
  struct {
    void setBuildPaused(bool) {}
  } glyphWarm_;
  struct {
    void suspended() {}
  } buildPolicy_;
  std::atomic<bool> chapterChanging{false};
  bool turnWhileLoading(bool isForwardTurn);
  bool refreshSectionFootnotesIfBuilt();
  bool openFootnotesPanel(const char* href = nullptr);
  int currentTocIndex() const;
  bool stepImageRefine();
  void stepVerticalBuild();
  bool runBackgroundWork();
  void applyProgressChange(const ProgressChangeResult& sync);
  void navigateToHref(const std::string& hrefStr, bool savePosition);
  bool addBookmark();
  void loadCachedBookmarks();
  void updateBookmarkFlag();
  void menuCaseGO_TO_PERCENT();  // that case of onReaderMenuConfirm()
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
    a.verticalSection = std::make_unique<EpubReaderActivity::VerticalSection>();
    a.currentPageText();
    assert(locks == 0);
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
    a.pageLinks_.links.resize(1);
    bool unanswered = false;
    assert(a.handlePageTap(false, true, false, unanswered));
    assert(a.movedTo == 2 && a.places_.pushed.page == 2 && !unanswered && locks == 0 && linkLocks == 0);
    renderBusy = true;  // a drawing page does not hold up a link tap
    EpubReaderActivity busy;
    busy.pageLinks_.links.resize(1);
    assert(busy.handlePageTap(false, true, false, unanswered));
    assert(busy.movedTo == 2 && locks == 0);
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
    // A vertical chapter starts to load while a skip waits: the end of its build would undo a skip back.
    EpubReaderActivity a;
    renderBeforeLock = [&a] {
      a.section.reset();
      a.verticalSection = std::make_unique<EpubReaderActivity::VerticalSection>();
      a.verticalSection->currentPage = 2;
      a.verticalLoad_.isLoading = true;
    };
    assert(!a.skipPages(-1) && a.verticalSection->currentPage == 2 && a.verticalSection->notices == 1 && locks == 0);
  }
  {
    // The chapter goes while a skip waits: only the way forward is still known.
    EpubReaderActivity back;
    renderBeforeLock = [&back] { back.section.reset(); };
    assert(!back.skipPages(-1) && back.movedTo == -1 && locks == 0);
    EpubReaderActivity on;
    renderBeforeLock = [&on] { on.section.reset(); };
    assert(on.skipPages(1) && on.movedTo == 2 && locks == 0);
  }
  {
    // A dropped chapter opens again at its place: a skip back goes to its start, a second one to the chapter before.
    EpubReaderActivity a;
    a.section.reset();
    a.placeToOpen.page_ = 3;
    assert(a.skipPages(-1) && a.movedTo == 1 && locks == 0);
    a.placeToOpen.page_ = 0;
    assert(a.skipPages(-1) && a.movedTo == 0 && locks == 0);
    // One that cannot be loaded is left.
    a.placeToOpen.page_ = 3;
    a.failedVerticalSpineIndex = 1;
    assert(a.skipPages(-1) && a.movedTo == 0 && locks == 0);
  }
  {
    // A chapter finished between frames, before render() put it on its page: the input counts from that page.
    const auto finishedOnPage2 = [](EpubReaderActivity& a) {
      a.section->currentPage = 0;
      a.verticalLoad_.isFinished = true;
      a.placeToOpen.page_ = 2;
    };
    EpubReaderActivity on;
    finishedOnPage2(on);
    assert(on.pageTurn(true) && on.section->currentPage == 3 && !on.verticalLoad_.finished() && locks == 0);
    EpubReaderActivity back;
    finishedOnPage2(back);
    assert(back.pageTurn(false) && back.movedTo == -1 && back.section->currentPage == 1 && locks == 0);
    EpubReaderActivity skip;
    finishedOnPage2(skip);
    assert(skip.skipPages(-1) && skip.movedTo == -1 && skip.section->currentPage == 0 && locks == 0);
  }
  {
    EpubReaderActivity a;
    assert(a.pageTurn(true) && a.section->currentPage == 3 && locks == 0 && a.yield_.inputs == 1);
    assert(a.pageTurn(true) && a.movedTo == 2 && locks == 0);
    a.section->currentPage = 0;
    assert(a.pageTurn(false) && a.movedTo == 0 && locks == 0);
  }
  {
    // The end of the book: a plugin app that replaces its screen gets it, without one the reader draws its own.
    EpubReaderActivity a;
    a.atEnd = true;
    assert(a.pageTurn(true) && a.handedOver == 0);
    endOfBookReplacer = true;
    assert(!a.pageTurn(true) && a.handedOver == 1 && locks == 0);
    a.bookFinished = true;
    assert(a.pageTurn(false) && a.handedOver == 1 && !a.bookFinished);
    endOfBookReplacer = false;
  }
  {
    // A vertical chapter starts to load while the turn waits for the lock: it counts only the pages laid out so far.
    EpubReaderActivity a;
    renderBeforeLock = [&a] {
      a.section.reset();
      a.verticalSection = std::make_unique<EpubReaderActivity::VerticalSection>();
      a.verticalSection->currentPage = 2;
      a.verticalSection->pageCount = 3;
      a.verticalLoad_.isLoading = true;
      a.verticalLoad_.shown = 2;
    };
    assert(a.pageTurn(true) && a.movedTo == -1 && a.verticalLoad_.asked == 3 && locks == 0);
  }
  {
    // The render task drops a chapter it could not read while the turn waits.
    EpubReaderActivity a;
    renderBeforeLock = [&a] { a.section.reset(); };
    assert(!a.pageTurn(true) && a.movedTo == -1 && locks == 0);
  }
  {
    // A chapter dropped to be laid out again: ActivityManager keeps a remote's turn until it is there.
    const RenderLock lock;
    EpubReaderActivity h;
    h.handleHorizontalPageReadFailure(false);
    assert(!h.section && h.chapterChanging);
    EpubReaderActivity suspended;
    assert(!suspended.suspendSectionBuild() && !suspended.section && suspended.chapterChanging);
    EpubReaderActivity v;
    v.section.reset();
    v.verticalSection = std::make_unique<EpubReaderActivity::VerticalSection>();
    v.handleVerticalPageReadFailure();
    assert(!v.verticalSection && v.chapterChanging);
  }
  {
    EpubReaderActivity a;  // presses made during a render, played together
    a.section->currentPage = 0;
    a.pendingManualTurn = 2;
    playingQueued = true;
    a.playQueuedTurns(/*buildServingTurns=*/false);
    assert(a.section->currentPage == 2 && a.turnsNoted == 1 && a.pendingManualTurn == 0 && locks == 0);
    assert(a.pagesNoted == 2);  // each queued press is a page
    for (const int8_t queued : {int8_t{1}, int8_t{-1}}) {
      EpubReaderActivity dropped;  // the chapter goes while they wait for the lock
      dropped.pendingManualTurn = queued;
      renderBeforeLock = [&dropped] { dropped.section.reset(); };
      dropped.playQueuedTurns(false);
      assert(dropped.movedTo == -1 && dropped.turnsNoted == 0 && locks == 0);
    }
    playingQueued = false;
  }
  {
    EpubReaderActivity a;
    assert(a.refreshSectionFootnotesIfBuilt());
    assert(a.pageLinks_.chapterNotes.size() == 2 && a.section->footnoteReads == 1 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.openFootnotesPanel();
    assert(a.pageLinks_.panelNotes.size() == 2 && a.panelStart == 0 && locks == 0);
  }
  {
    EpubReaderActivity a;
    assert(a.currentTocIndex() == 1 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.lastRenderCompleteMs = 500;
    a.imagePage_.queuedKey = (1u << 16) | 2u;
    renderBusy = true;  // a page being drawn is not idle
    assert(!a.stepImageRefine() && locks == 0);
    renderBusy = false;
    // Not while a message covers the page: the grays would be painted over it.
    a.clippings_.shown = true;
    assert(!a.stepImageRefine());
    a.clippings_.shown = false;
    assert(a.stepImageRefine() && a.imagePage_.requestedKey == ((1u << 16) | 2u) && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.verticalSection = std::make_unique<EpubReaderActivity::VerticalSection>();
    a.stepVerticalBuild();
    assert(a.savedVerticalText_.steps == 1 && locks == 0);
    assert(a.pagesUntilFullRefresh == 1);  // not checked to the end yet: no redraw
    renderBusy = true;  // skipped without waiting while a page is drawn
    a.stepVerticalBuild();
    assert(a.savedVerticalText_.steps == 1 && locks == 0);
    renderBusy = false;
    a.stepVerticalBuild();  // the last record: the highlights are compared under the lock
    assert(a.savedVerticalText_.steps == 2 && a.pagesUntilFullRefresh == 2 && locks == 0);
    a.pagesUntilFullRefresh = 1;
    a.stepVerticalBuild();  // nothing left to look at
    assert(a.pagesUntilFullRefresh == 1);
    a.earlyPage_.oweMarks();  // a page kept while an input waited
    a.stepVerticalBuild();
    assert(a.pagesUntilFullRefresh == 2 && !a.earlyPage_.marksOwed() && locks == 0);
  }
  {
    EpubReaderActivity a;
    assert(!a.runBackgroundWork() && a.idleWork_.scannedPage == 2 && locks == 0);
    renderBusy = true;  // no scan step on a page being drawn, and no wait for it
    EpubReaderActivity busy;
    assert(!busy.runBackgroundWork() && busy.idleWork_.scannedPage == -1 && locks == 0);
    renderBusy = false;
  }
  {
    EpubReaderActivity a;
    ProgressChangeResult sync;
    sync.spineIndex = 1;
    sync.page = 3;
    sync.totalPages = 4;
    a.applyProgressChange(sync);  // the same chapter and layout: the page is set in place
    assert(a.section->currentPage == 3 && a.movedTo == -1 && locks == 0);
    sync.totalPages = 9;  // another layout: mapped through the book
    sync.hasSavedProgress = true;
    a.applyProgressChange(sync);
    assert(a.movedTo == 0 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.navigateToHref("notes.xhtml#a", true);
    assert(a.movedTo == 2 && a.places_.pushed.spineIndex == 1 && a.places_.pushed.page == 2 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.section.reset();  // a chapter still loading: no wait for it
    renderBusy = true;
    waits = 0;
    assert(!a.addBookmark() && locks == 0 && waits == 0);
    renderBusy = false;
  }
  {
    EpubReaderActivity a;
    assert(a.addBookmark() && a.bookmarks_.list.size() == 1 && locks == 0);
    assert(a.bookmarks_.list[0].computedChapterProgress == 2 && a.bookmarks_.list[0].visibleTextOffset == 7);
  }
  {
    EpubReaderActivity a;  // after a menu screen
    a.loadCachedBookmarks();
    assert(a.bookmarks_.flagUpdates == 1 && locks == 0);
  }
  {
    EpubReaderActivity a;
    a.menuCaseGO_TO_PERCENT();
    assert(a.percentStart == 25 && locks == 0);
  }
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "main_loop_lock.cpp"
    executable = Path(directory) / "main_loop_lock"
    cpp.write_text(harness)
    headers = [
        f'-DQUEUED_TURNS_H="{QUEUED_TURNS}"',
        f'-DPANEL_STATE_H="{PANEL_STATE}"',
        f'-DEARLY_PAGE_H="{EARLY_PAGE}"',
        f'-DTHREAD_SAFETY_H="{THREAD_SAFETY}"',
        f'-DTAP_ZONES_H="{TAP_ZONES}"',
    ]
    command = ["c++", "-std=c++20", "-Wall", *headers, str(cpp), "-o", str(executable)]
    subprocess.run(command, check=True)
    subprocess.run([str(executable)], check=True)
print("Reader main loop lock checks passed")
