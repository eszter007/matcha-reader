"""Run with python3 test/test_xtc_saved_page.py (requires a host C++ compiler).

Compiles the progress load and save of the XTC and manga readers against a fake card: a saved page that could
not be read is kept until the reader moves.
"""

from saved_page_stubs import function, run

code = function("PagedReaderActivity.cpp", "bool PagedReaderActivity::mustKeepSavedPage(")
for name in ("Xtc", "Manga"):
    for method in ("saveProgress", "loadProgress"):
        code += function(f"{name}ReaderActivity.cpp", f"void {name}ReaderActivity::{method}()")

run(r"""
#include <Logging.h>
#include <cassert>
#include <memory>
#include "util/ProgressFile.h"
struct Book {
  std::string getCachePath() const { return "/cache"; }
  uint32_t getPageCount() const { return 300; }
};
struct PagedReaderActivity {
  uint32_t currentPage = 0;
  bool progressKnown = false;
  bool mustKeepSavedPage(const std::string& cachePath) const;
};
struct XtcReaderActivity : PagedReaderActivity {
  std::shared_ptr<Book> xtc = std::make_shared<Book>();
  void saveProgress();
  void loadProgress();
};
struct MangaReaderActivity : PagedReaderActivity {
  enum class ViewMode { FullPage, PanelZoom };
  std::shared_ptr<Book> book = std::make_shared<Book>();
  int currentPanel = -1;
  int openedPanel = -1;
  bool panelsOnlyMode = false, panelPrefetchArmed = false, openedFinished = false;
  ViewMode viewMode = ViewMode::FullPage;
  void saveProgress();
  void loadProgress();
};
""" + code + r"""
std::string saved(const XtcReaderActivity&, uint8_t low, uint8_t high = 0) {
  return std::string{static_cast<char>(low), static_cast<char>(high), 0, 0};
}
std::string saved(const MangaReaderActivity&, uint8_t low, uint8_t high = 0) {
  return std::string{static_cast<char>(low), static_cast<char>(high), 0, 0, '\xff', '\xff', 0, 0};
}
// The card recovers between loading the book and painting its first page.
template <class Reader>
Reader open(bool loadFails = false) {
  Reader reader;
  Storage.cardFails = loadFails;
  reader.loadProgress();
  Storage.cardFails = false;
  reader.saveProgress();
  return reader;
}
template <class Reader>
void show(Reader& reader, uint32_t page) {
  reader.currentPage = page;
  reader.saveProgress();
}
template <class Reader>
void check() {
  const auto at = [](uint8_t low, uint8_t high = 0) { return saved(Reader{}, low, high); };
  const std::string deep = at(4, 1);

  // A new book starts on the first page and saves it.
  Storage.file.reset();
  assert(open<Reader>().currentPage == 0);
  assert(Storage.file == at(0));

  // A readable page is restored, and paging back to the first page is saved.
  Storage.file = deep;
  auto reader = open<Reader>();
  assert(reader.currentPage == 260);
  assert(Storage.file == deep);
  show(reader, 0);
  assert(Storage.file == at(0));

  // A card error on open keeps the saved page, and the next open finds it.
  Storage.file = deep;
  reader = open<Reader>(true);
  assert(reader.currentPage == 0);
  reader.saveProgress();
  assert(Storage.file == deep);
  assert(open<Reader>().currentPage == 260);

  // Turning a page saves again, including back on the first page.
  reader = open<Reader>(true);
  show(reader, 1);
  assert(Storage.file == at(1));
  show(reader, 0);
  assert(Storage.file == at(0));

  // A failed save does not count as knowing the position.
  Storage.file = deep;
  reader = open<Reader>(true);
  Storage.cardFails = true;
  show(reader, 1);
  Storage.cardFails = false;
  show(reader, 0);
  assert(Storage.file == deep);

  // A short file is kept on open and replaced after a page turn.
  Storage.file = "x";
  reader = open<Reader>();
  assert(Storage.file == "x");
  show(reader, 2);
  assert(Storage.file == at(2));
}
int main() {
  check<XtcReaderActivity>();
  check<MangaReaderActivity>();

  // A book without full pages opens on a panel by itself: not a move.
  const std::string deep = saved(MangaReaderActivity{}, 4, 1);
  Storage.file = deep;
  MangaReaderActivity panelsOnly;
  Storage.cardFails = true;
  panelsOnly.loadProgress();
  Storage.cardFails = false;
  panelsOnly.currentPanel = panelsOnly.openedPanel = 1;
  panelsOnly.saveProgress();
  assert(Storage.file == deep);
  panelsOnly.currentPanel = 2;
  panelsOnly.saveProgress();
  assert(open<MangaReaderActivity>().currentPanel == 2);

  // A step to a panel of the first page is a move.
  Storage.file = deep;
  auto manga = open<MangaReaderActivity>(true);
  manga.currentPanel = 0;
  manga.saveProgress();
  assert(open<MangaReaderActivity>().currentPanel == 0);
  assert(open<MangaReaderActivity>().currentPage == 0);
}
""")
print("XTC and manga saved page tests passed")
