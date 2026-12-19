// Lays out the chapters in chapters/ with the real parser and line layout and compares every page
// with the text in expected/. README.md says how to read and how to regenerate the snapshots.
#include <Epub.h>
#include <Epub/BookFontMap.h>
#include <Epub/Page.h>
#include <Epub/ParagraphIndent.h>
#include <Epub/css/CssParser.h>
#include <Epub/hyphenation/Hyphenator.h>
#include <Epub/parsers/ChapterHtmlSlimParser.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "PageDump.h"
#include "test/ScopedTempDir.h"

namespace fs = std::filesystem;

namespace {

constexpr int SD_FONT = 1000;    // a font with a single size, as from the SD card
constexpr int BOOK_FONT = 2000;  // the publisher font "Bookface"

struct Settings {
  int font = NOTOSERIF_14_FONT_ID;
  float lineSpacing = 1.0f;
  CssTextAlign alignment = CssTextAlign::None;  // None = the book's own
  uint16_t width = 440;
  uint16_t height = 600;
  bool paragraphSpacing = false;
  uint8_t indent = paragraph_indent::BOOK;
  int8_t characterSpacing = 0;
  uint8_t wordSpacing = 100;
  bool hyphenation = false;
  bool focusReading = false;
  bool furigana = true;
  bool hideGeneratedRuby = false;
  uint16_t rubyScale = ruby::HALF;
  bool embeddedStyle = true;
  bool css = true;  // false: no stylesheet at all
  bool sideMargins = true;
  uint8_t images = 0;  // 0 shown, 1 alt text, 2 left out
  bool bookFont = false;
  bool standalone = false;  // a page outside a book; its images are files beside it
  const char* language = "en";
};

struct Case {
  const char* name;     // expected/<name>.txt
  const char* chapter;  // chapters/<chapter>.xhtml
  Settings settings = {};
};

// What gtest prints for a case.
void PrintTo(const Case& testCase, std::ostream* out) { *out << testCase.name; }

#include "LayoutCases.h"

std::string readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

void writeFile(const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

// The files a standalone page shows: some the header probe reads, one only the decoder does, and some
// nothing reads.
void writeStandaloneImages(const fs::path& folder) {
  const auto writePng = [&folder](const char* name, const int width, const int height) {
    const auto header = Epub::pngHeader(width, height);
    writeFile(folder / name, std::string(header.begin(), header.end()));
  };
  writePng("probe.png", 120, 80);
  writePng("wide.png", 900, 500);
  writeFile(folder / "decoder.bmp", "90x60");
  writeFile(folder / "broken.bmp", "BM");
  writeFile(folder / "broken.webp", "no decoder");
  writeFile(folder / "long.png", std::string(70000, ' '));
}

std::string layOut(const Case& testCase) {
  const Settings& set = testCase.settings;
  const ScopedTempDir temp;
  const std::string chapter = (fs::path(LAYOUT_SNAPSHOT_DIR) / "chapters" / testCase.chapter).string() + ".xhtml";

  if (set.bookFont) {
    const uint16_t key = fontFamilyKeyOf("Bookface");
    bookfonts::setFamilies(&key, &BOOK_FONT, 1);
  } else {
    bookfonts::clear();
  }
  Hyphenator::setPreferredLanguage(set.language, false);

  // Without its leading slash, which normalisePath() drops too.
  const std::string folder = temp.path().string().substr(1) + "/";
  std::shared_ptr<Epub> epub;
  std::string contentBase = "text/";
  if (set.standalone) {
    writeStandaloneImages(temp.path());
    contentBase = folder;
  } else {
    epub = std::make_shared<Epub>();
    epub->language = set.language;
  }

  GfxRenderer renderer;
  renderer.rubyScale_ = set.rubyScale;
  CssParser css(temp.path().string());
  if (set.css) css.loadStyleBlocks(chapter);

  std::string out;
  int pages = 0;
  int popups = 0;
  const auto onPage = [&](std::unique_ptr<Page> page, const uint16_t paragraph, const uint16_t listItem,
                          const uint32_t visibleOffset) {
    out += "page " + std::to_string(pages++) + " paragraph=" + std::to_string(paragraph) +
           " item=" + std::to_string(listItem) + " text=" + std::to_string(visibleOffset) + "\n" +
           dumpPage(*page, folder);
  };
  ChapterHtmlSlimParser parser(
      epub, chapter, renderer, set.font, set.lineSpacing, set.paragraphSpacing, static_cast<uint8_t>(set.alignment),
      set.width, set.height, set.hyphenation, set.focusReading, set.furigana, onPage, set.embeddedStyle, contentBase,
      (temp.path() / "img_").string(), set.images, {"toc-1", "toc-2"}, [&] { ++popups; }, set.css ? &css : nullptr,
      set.sideMargins);
  parser.setTextSpacing(set.characterSpacing, set.wordSpacing);
  parser.setParagraphIndentSpaces(set.indent);
  parser.setGeneratedRubyHidden(set.hideGeneratedRuby);
  EXPECT_TRUE(parser.parseAndBuildPages());

  out += "chapter\n";
  int anchorPage = -1;
  for (const auto& [id, page] : parser.getAnchors()) {
    if (page != anchorPage)
      out += (anchorPage < 0 ? "  anchors on page " : "\n  anchors on page ") + std::to_string(page) + ":";
    anchorPage = page;
    out += " " + id;
  }
  if (anchorPage >= 0) out += "\n";
  for (const auto& [page, note] : parser.getSectionFootnotes()) {
    out += "  note \"" + std::string(note.number) + "\" " + note.href + " page=" + std::to_string(page) + "\n";
  }
  for (const auto& [base, reading] : parser.rubyHarvest) out += "  reading " + base + " " + reading + "\n";
  out += "  characters=" + std::to_string(parser.getVisibleTextChars()) +
         " readable=" + std::to_string(parser.getReadableTextChars()) + " popups=" + std::to_string(popups) + "\n";
  return out;
}

// Names the first page that differs and shows the first changed row with the rows above it.
std::string firstDifference(const std::string& expected, const std::string& actual) {
  std::istringstream want(expected);
  std::istringstream got(actual);
  std::string page = "the first page";
  std::vector<std::string> above;
  for (int row = 1;; ++row) {
    std::string wantRow;
    std::string gotRow;
    const bool haveWant = static_cast<bool>(std::getline(want, wantRow));
    const bool haveGot = static_cast<bool>(std::getline(got, gotRow));
    if (!haveWant && !haveGot) return "";
    if (!haveWant) wantRow = "(end)";
    if (!haveGot) gotRow = "(end)";
    // Rows added to or missing from the end of a page belong to that page.
    const auto isHeader = [](const std::string& row) { return !row.empty() && row[0] != ' '; };
    if (isHeader(wantRow) && isHeader(gotRow)) page = wantRow.starts_with("page") ? wantRow : gotRow;
    if (haveWant != haveGot || wantRow != gotRow) {
      std::string out = "First change: " + page + ", row " + std::to_string(row) + "\n";
      for (size_t i = above.size() > 4 ? above.size() - 4 : 0; i < above.size(); ++i) out += "  " + above[i] + "\n";
      return out + "- " + wantRow + "\n+ " + gotRow + "\n";
    }
    above.push_back(wantRow);
  }
}

class LayoutSnapshotTest : public ::testing::TestWithParam<Case> {};

TEST_P(LayoutSnapshotTest, MatchesSavedPages) {
  const Case& testCase = GetParam();
  const std::string file = std::string(testCase.name) + ".txt";
  const fs::path expectedPath = fs::path(LAYOUT_SNAPSHOT_DIR) / "expected" / file;
  const std::string actual = layOut(testCase);

  if (std::getenv("UPDATE_LAYOUT_SNAPSHOTS") != nullptr) {
    writeFile(expectedPath, actual);
    return;
  }
  const std::string expected = readFile(expectedPath);
  if (actual == expected) return;
  const fs::path actualPath = fs::path(LAYOUT_SNAPSHOT_OUTPUT_DIR) / file;
  fs::create_directories(actualPath.parent_path());
  writeFile(actualPath, actual);
  FAIL() << firstDifference(expected, actual) << "All changes: git diff --no-index " << expectedPath.string() << " "
         << actualPath.string() << "\nIf the change is wanted: test/layout_snapshot/README.md, Regenerate";
}

INSTANTIATE_TEST_SUITE_P(Chapters, LayoutSnapshotTest, ::testing::ValuesIn(CASES),
                         [](const auto& info) { return std::string(info.param.name); });

// A snapshot no case writes would never fail.
TEST(LayoutSnapshotFiles, EverySnapshotHasACase) {
  std::set<std::string> cases;
  for (const Case& testCase : CASES) EXPECT_TRUE(cases.insert(testCase.name).second) << testCase.name << " twice";
  for (const auto& entry : fs::directory_iterator(fs::path(LAYOUT_SNAPSHOT_DIR) / "expected")) {
    EXPECT_TRUE(cases.contains(entry.path().stem().string())) << entry.path() << " belongs to no case";
  }
}

}  // namespace
