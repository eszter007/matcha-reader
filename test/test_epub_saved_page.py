"""Run with python3 test/test_epub_saved_page.py (requires a host C++ compiler).

Compiles the EPUB reader's progress load and save against a fake card: a saved position that could not be
read is kept until the reader moves.
"""

from saved_page_stubs import function, part, run

CPP = "EpubReaderActivity.cpp"
load = part(CPP, "  bool progressLoaded = false;", "  // The book's language decides everything below.")
save = function(CPP, "bool EpubReaderActivity::saveProgress(")
record = part("EpubReaderActivity.h", "  struct SavedRecord {", "  // Chapter title shown in the status bar")
save_after_render = part("EpubReaderActivityDrawing.cpp", "  const SavedRecord now{", "\n}\n")

run(r"""
#include <Epub.h>
#include <Logging.h>
#include <cassert>
#include <memory>
#include "EpubReaderUtils.h"
#include "PlaceToOpen.h"
struct Settings {
  int8_t vertical = -1, furigana = -1;
  void loadChoices(uint8_t v, uint8_t f) { vertical = static_cast<int8_t>(v), furigana = static_cast<int8_t>(f); }
  int8_t verticalByte() const { return vertical; }
  int8_t furiganaByte() const { return furigana; }
  int8_t ownFurigana() const { return furigana; }
};
struct Places {
  void noteRecentPage(int, int, int, int, uint8_t, std::optional<uint32_t>) {}
};
struct Totals {
  int bookPageFor(int, int) const { return 1; }
};
struct EpubReaderActivity {
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  int currentSpineIndex = 0;
  PlaceToOpen placeToOpen;
  Settings bookSettings_;
  Places places_;
  Totals bookTotals_;
  int page = 0;
  int pageCount = 10;
""" + record + r"""
  int pageBasedPercent(int, int) const { return 1; }
  std::optional<uint32_t> visibleOffsetForPage(int) const { return std::nullopt; }
  bool saveProgress(int spineIndex, int currentPage, int pageCount,
                    std::optional<uint32_t> fallbackOffset = std::nullopt);
  void load() {
""" + load + r"""
    (void)progressSize;
    page = placeToOpen.page();
  }
  void paint() {
""" + save_after_render + r"""
  }
  void show(int spine, int newPage) {
    currentSpineIndex = spine;
    page = newPage;
    paint();
  }
};
""" + save + r"""
std::string saved(int spine, int page, int pages = 10) {
  return std::string{static_cast<char>(spine), 0, static_cast<char>(page), 0, static_cast<char>(pages), 0,
                     '\xff', '\xff', 1};
}
// The card recovers between loading the book and painting its first page.
EpubReaderActivity open(int textSpine, bool loadFails = false) {
  EpubReaderActivity reader;
  reader.epub->textSpine = textSpine;
  Storage.cardFails = loadFails;
  reader.load();
  Storage.cardFails = false;
  reader.paint();
  return reader;
}
bool at(const EpubReaderActivity& reader, int spine, int page) {
  return reader.currentSpineIndex == spine && reader.page == page;
}
void check(const int textSpine) {
  const std::string deep = saved(3, 7);

  // A new book opens at its text and saves that.
  Storage.file.reset();
  assert(at(open(textSpine), textSpine, 0));
  assert(Storage.file == saved(textSpine, 0));

  // Every accepted size is restored; paging back to the opening page is saved.
  for (const size_t size : {4, 6, 9}) {
    Storage.file = deep;
    Storage.file->resize(size);
    auto reader = open(textSpine);
    assert(at(reader, 3, 7));
    reader.show(textSpine, 0);
    assert(Storage.file == saved(textSpine, 0));
  }

  // A card error on open keeps the saved position, and the next open finds it.
  Storage.file = deep;
  auto reader = open(textSpine, true);
  assert(at(reader, textSpine, 0));
  reader.pageCount = 12;  // the chapter total grows while it is laid out
  reader.paint();
  assert(reader.saveProgress(textSpine, 0, 12));  // a sync started here goes ahead
  assert(Storage.file == deep);
  assert(at(open(textSpine), 3, 7));

  // Any move saves again, including going back to the opening page.
  reader = open(textSpine, true);
  reader.show(textSpine, 1);
  assert(Storage.file == saved(textSpine, 1));
  reader.show(textSpine, 0);
  assert(Storage.file == saved(textSpine, 0));
  Storage.file = deep;
  reader = open(textSpine, true);
  reader.show(textSpine + 1, 0);
  assert(Storage.file == saved(textSpine + 1, 0));

  // A failed save does not count as knowing the position.
  Storage.file = deep;
  reader = open(textSpine, true);
  Storage.cardFails = true;
  reader.show(textSpine, 1);
  Storage.cardFails = false;
  assert(reader.saveProgress(textSpine, 0, 10));
  assert(Storage.file == deep);

  // Deleting the cache removes the file, so the position is saved again.
  Storage.file.reset();
  assert(reader.saveProgress(textSpine, 0, 10));
  assert(Storage.file == saved(textSpine, 0));

  // A file of the wrong size is kept on open and replaced after a move.
  Storage.file = "x";
  reader = open(textSpine);
  assert(at(reader, textSpine, 0) && Storage.file == "x");
  reader.show(textSpine, 2);
  assert(Storage.file == saved(textSpine, 2));
}
int main() {
  check(0);
  check(2);
}
""")
print("EPUB saved page tests passed")
