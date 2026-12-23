// A chapter's saved horizontal pages: when they are used, kept and laid out again.
#include <ComplexShaper.h>
#include <Epub/Page.h>
#include <Epub/Section.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "test/ScopedTempDir.h"

void ComplexShaper::setDocumentLanguage(const char*) {}

namespace {

class SectionCache : public testing::Test {
 protected:
  void SetUp() override {
    epub = std::make_shared<Epub>();
    epub->cachePath = dir.path().string();
    epub->html = "<html><head><title>t</title></head><body>";
    for (int i = 0; i < 400; i++) epub->html += "<p>one two three four five six seven eight nine ten</p>";
    epub->html += "</body></html>";
    std::filesystem::create_directories(dir.path() / "sections");
    spec.viewportWidth = 400;
    spec.viewportHeight = 300;
  }
  std::string path() const { return epub->cachePath + "/sections/0.bin"; }
  bool saved() const { return std::filesystem::exists(path()); }
  void build() { ASSERT_TRUE(Section(epub, 0, renderer).createSectionFile(spec)); }
  bool load(const ReaderRenderSpec& with) { return Section(epub, 0, renderer).loadSectionFile(with); }

  // Fails each read and each seek of an open in turn, once or from there on. One failure costs a second try, a card
  // that keeps failing no more than that, and the file must stay.
  void failEachCall() {
    Section whole(epub, 0, renderer);
    ASSERT_TRUE(whole.loadSectionFile(spec));
    for (int* const calls : {&HalFileTest::readsUntilFailure, &HalFileTest::seeksUntilFailure}) {
      for (const bool keepFailing : {false, true}) {
        for (int n = 0;; n++) {
          ASSERT_LT(n, 200);
          Section section(epub, 0, renderer);
          HalFileTest::keepFailing = keepFailing;
          *calls = n;
          Storage.readOpens = 0;
          const bool loaded = section.loadSectionFile(spec);
          const bool noError = HalFileTest::failures == 0;
          HalFileTest::reset();
          ASSERT_TRUE(saved()) << n;
          if (noError) {
            EXPECT_TRUE(loaded) << n;
            EXPECT_EQ(Storage.readOpens, 1) << n;
            break;
          }
          EXPECT_EQ(loaded, !keepFailing) << n;
          EXPECT_EQ(Storage.readOpens, 2) << n;
          if (!loaded) continue;
          EXPECT_EQ(section.pageCount, whole.pageCount) << n;
          EXPECT_EQ(section.visibleChars, whole.visibleChars) << n;
          EXPECT_EQ(section.readableChars, whole.readableChars) << n;
        }
      }
    }
    EXPECT_TRUE(load(spec));
  }

  ScopedTempDir dir;
  GfxRenderer renderer;
  ReaderRenderSpec spec;
  std::shared_ptr<Epub> epub;
};

}  // namespace

TEST_F(SectionCache, ACardErrorKeepsTheSavedPages) {
  build();
  failEachCall();
}

TEST_F(SectionCache, ACardErrorKeepsThePagesOfAStoppedBuild) {
  {
    Section section(epub, 0, renderer);
    ASSERT_TRUE(section.startBuild(spec));
    section.buildSomeMore(2);
    ASSERT_GT(section.pageCount, 0);
    ASSERT_TRUE(section.isBuilding());
  }
  Section section(epub, 0, renderer);
  ASSERT_TRUE(section.loadSectionFile(spec));
  ASSERT_TRUE(section.isPartial());
  failEachCall();
}

// The file of an old layout stays after a card error. Its page numbers are not those of the build that follows.
TEST_F(SectionCache, ABuildDoesNotUseAFileItCouldNotRead) {
  build();
  Section section(epub, 0, renderer);
  ASSERT_TRUE(section.loadSectionFile(spec));
  const uint32_t late = section.getVisibleTextOffsetForPage(section.pageCount - 1).value();
  ASSERT_TRUE(section.getPageForVisibleTextOffset(late).has_value());

  spec.viewportWidth = 200;
  Section other(epub, 0, renderer);
  HalFileTest::keepFailing = true;
  HalFileTest::readsUntilFailure = 0;
  ASSERT_FALSE(other.loadSectionFile(spec));
  HalFileTest::reset();
  ASSERT_TRUE(saved());
  ASSERT_TRUE(other.startBuild(spec));
  ASSERT_TRUE(other.buildSomeMore(2));
  ASSERT_TRUE(other.isBuilding());
  EXPECT_EQ(other.getPageForVisibleTextOffset(late), std::nullopt);
  EXPECT_EQ(other.getVisibleTextOffsetForPage(other.pageCount), std::nullopt);
  EXPECT_EQ(other.loadPageAt(other.pageCount), nullptr);
  EXPECT_TRUE(other.getPageForVisibleTextOffset(0).has_value());

  ASSERT_TRUE(other.buildSomeMore(0));
  const auto page = other.getPageForVisibleTextOffset(late);
  ASSERT_TRUE(page.has_value());
  EXPECT_LE(other.getVisibleTextOffsetForPage(*page).value(), late);
}

TEST_F(SectionCache, ABuildUsesThePagesOfAStoppedOne) {
  {
    Section section(epub, 0, renderer);
    ASSERT_TRUE(section.startBuild(spec));
    ASSERT_TRUE(section.buildSomeMore(8));
    ASSERT_TRUE(section.isBuilding());
  }
  Section section(epub, 0, renderer);
  ASSERT_TRUE(section.loadSectionFile(spec));
  const int lastPage = section.pageCount - 1;
  const uint32_t late = section.getVisibleTextOffsetForPage(lastPage).value();
  ASSERT_TRUE(section.startBuild(spec));
  ASSERT_TRUE(section.buildSomeMore(1));
  EXPECT_EQ(section.getPageForVisibleTextOffset(late), std::optional<int>(lastPage));
}

// Whichever card read fails, the chapter is not saved without a part of its styles: those of the book, or its own.
TEST_F(SectionCache, AFailedReadOfTheStylesSavesNoChapter) {
  epub->html = "<html><head><style>.own{margin-top:90px}</style></head><body>";
  for (int i = 0; i < 20; i++) epub->html += "<p class=\"book\">one</p><p class=\"own\">two</p>";
  epub->html += "</body></html>";
  CssParser css(epub->cachePath);
  const std::string sheet = (dir.path() / "s.css").string();
  std::ofstream(sheet) << ".book{margin-top:120px}";
  {
    HalFile in;
    ASSERT_TRUE(in.open(sheet.c_str(), "rb"));
    ASSERT_TRUE(css.loadFromStream(in));
    ASSERT_TRUE(css.saveToCache());
  }
  epub->css = &css;
  build();
  Section whole(epub, 0, renderer);
  ASSERT_TRUE(whole.loadSectionFile(spec));
  int stopped = 0;
  for (int n = 0;; n++) {
    ASSERT_LT(n, 500);
    std::filesystem::remove(path());
    Section section(epub, 0, renderer);
    HalFileTest::readsUntilFailure = n;
    const bool built = section.createSectionFile(spec);
    const bool noError = HalFileTest::failures == 0;
    HalFileTest::reset();
    if (built) {
      EXPECT_EQ(section.pageCount, whole.pageCount) << n;
    } else {
      stopped++;
      EXPECT_FALSE(saved()) << n;
    }
    if (noError) break;
  }
  EXPECT_GT(stopped, 0);
  build();
}

// On a low heap a chapter with many classes is saved with the styles of only the first ones, and marked. The reader
// lays it out again once there is clearly more memory; other opens use it as it is.
TEST_F(SectionCache, AChapterWithoutAllItsStylesIsLaidOutAgainWithMoreMemory) {
  epub->html = "<html><body>";
  std::string rules;
  for (int i = 0; i < 100; i++) rules += ".c" + std::to_string(i) + "{margin-top:90px}";
  for (int i = 0; i < 1000; i++) epub->html += "<p class=\"c" + std::to_string(i % 100) + "\">one two three</p>";
  epub->html += "</body></html>";
  CssParser css(epub->cachePath);
  const std::string sheet = (dir.path() / "s.css").string();
  std::ofstream(sheet) << rules;
  {
    HalFile in;
    ASSERT_TRUE(in.open(sheet.c_str(), "rb"));
    ASSERT_TRUE(css.loadFromStream(in));
    ASSERT_TRUE(css.saveToCache());
  }
  epub->css = &css;
  build();
  Section styled(epub, 0, renderer);
  ASSERT_TRUE(styled.loadSectionFile(spec));
  const std::string mark = path() + ".deg";
  EXPECT_FALSE(std::filesystem::exists(mark));

  constexpr uint32_t LOW = 100 * 1024;
  for (const bool stopped : {false, true}) {
    SCOPED_TRACE(stopped);
    ASSERT_TRUE(styled.clearCache());
    ESP.maxAllocHeap = LOW;
    fake::largestBlock = 20 * 1024;
    {
      Section section(epub, 0, renderer);
      EXPECT_FALSE(section.loadSectionFile(spec, true));
      if (stopped) {
        EXPECT_TRUE(section.startBuild(spec));
        EXPECT_TRUE(section.buildSomeMore(3));
        EXPECT_TRUE(section.isBuilding());
      } else {
        EXPECT_TRUE(section.createSectionFile(spec));
        EXPECT_LT(section.pageCount, styled.pageCount);
      }
    }
    fake::largestBlock = size_t{1} << 30;
    EXPECT_TRUE(std::filesystem::exists(mark));

    ESP.maxAllocHeap = LOW + 16 * 1024 - 1;
    EXPECT_TRUE(Section(epub, 0, renderer).loadSectionFile(spec, true));
    ESP.maxAllocHeap = LOW + 16 * 1024;
    EXPECT_TRUE(load(spec));
    Section again(epub, 0, renderer);
    EXPECT_FALSE(again.loadSectionFile(spec, true));
    EXPECT_FALSE(std::filesystem::exists(mark));
    EXPECT_TRUE(again.createSectionFile(spec));
    EXPECT_EQ(again.pageCount, styled.pageCount);
    EXPECT_FALSE(std::filesystem::exists(mark));
    ESP.maxAllocHeap = UINT32_MAX;
    EXPECT_TRUE(Section(epub, 0, renderer).loadSectionFile(spec, true));
  }

  // Built in the background, with the font memory released: the reader tries again when all styles are likely to fit.
  ASSERT_TRUE(styled.clearCache());
  ESP.maxAllocHeap = LOW;
  fake::largestBlock = 20 * 1024;
  {
    Section section(epub, 0, renderer);
    EXPECT_FALSE(section.loadSectionFile(spec));
    EXPECT_TRUE(section.createSectionFile(spec));
  }
  fake::largestBlock = size_t{1} << 30;
  EXPECT_TRUE(load(spec));
  ESP.maxAllocHeap = 40 * 1024 - 1;
  EXPECT_TRUE(Section(epub, 0, renderer).loadSectionFile(spec, true));
  ESP.maxAllocHeap = 40 * 1024;
  EXPECT_FALSE(Section(epub, 0, renderer).loadSectionFile(spec, true));
  ESP.maxAllocHeap = UINT32_MAX;
}

TEST_F(SectionCache, AFileCutShortIsLaidOutAgain) {
  for (const int bytes : {0, 1, 20, 50}) {
    build();
    std::filesystem::resize_file(path(), bytes);
    EXPECT_FALSE(load(spec)) << bytes;
    EXPECT_FALSE(saved()) << bytes;
  }
}

TEST_F(SectionCache, AMissingOrOldFileIsNotOpenedTwice) {
  Storage.readOpens = 0;
  EXPECT_FALSE(load(spec));
  EXPECT_EQ(Storage.readOpens, 0);
  build();
  spec.fontId++;
  Storage.readOpens = 0;
  EXPECT_FALSE(load(spec));
  EXPECT_EQ(Storage.readOpens, 1);
}

TEST_F(SectionCache, EachLayoutValueIsPartOfTheCacheKey) {
  using Change = void (*)(ReaderRenderSpec&);
  const Change changes[] = {
      [](ReaderRenderSpec& s) { s.fontId++; },
      [](ReaderRenderSpec& s) { s.lineCompression = 1.1f; },
      [](ReaderRenderSpec& s) { s.extraParagraphSpacing = true; },
      [](ReaderRenderSpec& s) { s.paragraphIndentSpaces++; },
      [](ReaderRenderSpec& s) { s.paragraphAlignment++; },
      [](ReaderRenderSpec& s) { s.viewportWidth++; },
      [](ReaderRenderSpec& s) { s.viewportHeight++; },
      [](ReaderRenderSpec& s) { s.hyphenationEnabled = true; },
      [](ReaderRenderSpec& s) { s.embeddedStyle = false; },
      [](ReaderRenderSpec& s) { s.imageRendering++; },
      [](ReaderRenderSpec& s) { s.focusReadingEnabled = true; },
      [](ReaderRenderSpec& s) { s.honorBookInsets = true; },
      [](ReaderRenderSpec& s) { s.furiganaEnabled = false; },
      [](ReaderRenderSpec& s) { s.characterSpacing = -1; },
      [](ReaderRenderSpec& s) { s.wordSpacingPercent++; },
      [](ReaderRenderSpec& s) { s.bookFontsSignature++; },
  };
  for (size_t i = 0; i < std::size(changes); i++) {
    build();
    EXPECT_TRUE(load(spec)) << i;
    ReaderRenderSpec changed = spec;
    changes[i](changed);
    EXPECT_FALSE(load(changed)) << i;
    EXPECT_FALSE(saved()) << i;
  }
}
