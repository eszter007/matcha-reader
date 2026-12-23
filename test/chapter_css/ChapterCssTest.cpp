// The CSS of a chapter on a heap of limited size.
#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>

#include "ChapterCss.h"
#include "FakeHeap.h"
#include "HtmlClassScan.h"
#include "test/ScopedTempDir.h"

namespace {

constexpr size_t HEADER = alignof(std::max_align_t);

void* take(const size_t bytes, const bool nothrow) {
  if (bytes > fakeheap::left()) {
    if (nothrow) return nullptr;
    fakeheap::restarted = true;
  }
  auto* block = static_cast<unsigned char*>(std::malloc(bytes + HEADER));
  if (!block) std::abort();
  *reinterpret_cast<size_t*>(block) = bytes;
  fakeheap::used += bytes;
  return block + HEADER;
}

void give(void* pointer) {
  if (!pointer) return;
  auto* block = static_cast<unsigned char*>(pointer) - HEADER;
  fakeheap::used -= *reinterpret_cast<size_t*>(block);
  std::free(block);
}

}  // namespace

void* operator new(const size_t bytes) { return take(bytes, false); }
void* operator new[](const size_t bytes) { return take(bytes, false); }
void* operator new(const size_t bytes, const std::nothrow_t&) noexcept { return take(bytes, true); }
void* operator new[](const size_t bytes, const std::nothrow_t&) noexcept { return take(bytes, true); }
void operator delete(void* p) noexcept { give(p); }
void operator delete[](void* p) noexcept { give(p); }
void operator delete(void* p, size_t) noexcept { give(p); }
void operator delete[](void* p, size_t) noexcept { give(p); }

namespace {

using chapter_css::Result;

class ChapterCss : public testing::Test {
 protected:
  // A book with `classes` classes, each of a style of its own, and a chapter that uses them all.
  void makeBook(const int classes, const std::string& styleBlock = {}) {
    std::string css = "p { text-indent: 1em; }\n";
    std::string body;
    for (int i = 0; i < classes; i++) {
      css += ".c" + std::to_string(i) + " { margin-left: " + std::to_string(i + 1) + "px; }\n";
      body += "<p class=\"c" + std::to_string(i) + "\">x</p>";
    }
    const std::string in = (dir_.path() / "in.css").string();
    std::ofstream(in) << css;
    std::ofstream(html()) << "<html><head>" << styleBlock << "</head><body>" << body << "</body></html>";
    CssParser writer(dir_.path().string());
    HalFile file;
    ASSERT_TRUE(file.open(in.c_str(), "rb"));
    ASSERT_TRUE(writer.beginCacheAppend());
    ASSERT_TRUE(writer.loadFromStream(file));
    ASSERT_TRUE(writer.appendRulesToCache());
    ASSERT_TRUE(writer.endCacheAppend(false));
  }
  std::string html() const { return (dir_.path() / "c.html").string(); }
  static bool has(const CssParser& css, const int i) {
    return css.resolveStyle("p", "c" + std::to_string(i)).hasMarginLeft();
  }
  // As a chapter layout does it.
  Result layOut(CssParser& css) const {
    const Result result = chapter_css::load(css, 0, html(), false);
    if (result != Result::Retry) return result;
    const Result saved = chapter_css::save(css, 0, html(), {});
    return saved == Result::Loaded ? chapter_css::load(css, 0, html(), false) : saved;
  }
  void TearDown() override {
    fakeheap::limit = SIZE_MAX;
    HalFileTest::readsUntilFailure = -1;
  }

  const ScopedTempDir dir_;
};

constexpr size_t KB = 1024;

}  // namespace

TEST_F(ChapterCss, EveryClassHasItsRulesWhenTheyFit) {
  makeBook(200, "<style>.own { margin-top: 1em; }</style>");
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  for (int i = 0; i < 200; i++) EXPECT_TRUE(has(css, i)) << i;
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}

TEST_F(ChapterCss, TheFirstClassesHaveTheirRulesWhenNotAllFit) {
  makeBook(200);
  CssParser css(dir_.path().string());
  fakeheap::limit = fakeheap::used + 72 * KB;
  const Result result = layOut(css);
  const size_t left = fakeheap::left();
  fakeheap::limit = SIZE_MAX;
  EXPECT_FALSE(fakeheap::restarted);
  ASSERT_EQ(result, Result::LoadedInPart);
  EXPECT_GE(left, chapter_css::MIN_FREE_HEAP);
  for (size_t i = 0; i < chapter_css::FEW_CLASSES; i++) EXPECT_TRUE(has(css, static_cast<int>(i))) << i;
  EXPECT_FALSE(has(css, 150));
  EXPECT_TRUE(css.resolveStyle("p", "").hasTextIndent());
}

// On any heap: no restart, all rules only when they leave the parser its room, and never a part that passes as all.
TEST_F(ChapterCss, NoHeapSizeRestartsOrHidesMissingRules) {
  makeBook(300);
  int few = 0;
  int all = 0;
  for (size_t heap = 4 * KB; heap < 120 * KB; heap += KB) {
    SCOPED_TRACE(heap / KB);
    std::filesystem::remove_all(dir_.path() / "chapter_css");
    CssParser css(dir_.path().string());
    fakeheap::limit = fakeheap::used + heap;
    const Result result = layOut(css);
    const size_t left = fakeheap::left();
    fakeheap::limit = SIZE_MAX;
    EXPECT_FALSE(fakeheap::restarted);
    fakeheap::restarted = false;
    if (result == Result::Loaded) {
      all++;
      EXPECT_TRUE(has(css, 240));
      EXPECT_GE(left, chapter_css::MIN_FREE_HEAP);
    } else if (result == Result::LoadedInPart) {
      few++;
      EXPECT_TRUE(has(css, 63));
      EXPECT_FALSE(has(css, 240));
    } else {
      EXPECT_EQ(result, Result::LowMemory);
      EXPECT_TRUE(css.empty());
    }
  }
  EXPECT_GT(few, 0);
  EXPECT_GT(all, 0);
}

// The file is made in little heap, also when the rules would not fit in it.
TEST_F(ChapterCss, TheRuleFileNeedsLittleHeap) {
  makeBook(300);
  CssParser css(dir_.path().string());
  fakeheap::limit = fakeheap::used + 12 * KB;
  const Result result = chapter_css::save(css, 0, html(), {});
  fakeheap::limit = SIZE_MAX;
  EXPECT_EQ(result, Result::Loaded);
  EXPECT_TRUE(css.empty());
  ASSERT_EQ(chapter_css::load(css, 0, html(), false), Result::Loaded);
  EXPECT_TRUE(has(css, 240));
}

// The rules of a long <style> block need not fit in memory together to be saved. If they are refused, nothing is saved.
TEST_F(ChapterCss, ALongStyleBlockIsSavedWholeInLittleHeap) {
  std::string own = "<style>";
  for (int i = 0; i < 300; i++) own += ".own" + std::to_string(i) + "{margin-top:" + std::to_string(i + 1) + "px}";
  own += ".own0{margin-top:999px}";  // a later rule for the same class wins
  makeBook(3, own + "</style>");
  int refused = 0;
  for (size_t heap = 6 * KB; heap < 60 * KB; heap += KB) {
    SCOPED_TRACE(heap / KB);
    std::filesystem::remove_all(dir_.path() / "chapter_css");
    CssParser css(dir_.path().string());
    fakeheap::limit = fakeheap::used + heap;
    const Result result = chapter_css::save(css, 0, html(), {});
    fakeheap::limit = SIZE_MAX;
    EXPECT_FALSE(fakeheap::restarted);
    fakeheap::restarted = false;
    if (result != Result::Loaded) {
      refused++;
      EXPECT_LT(heap, 32 * KB);
      EXPECT_EQ(result, Result::LowMemory);
      EXPECT_FALSE(std::filesystem::exists(css.chapterRulesPath(0)));
      continue;
    }
    ASSERT_EQ(chapter_css::load(css, 0, html(), false), Result::Loaded);
    EXPECT_FLOAT_EQ(css.resolveStyle("p", "own0").marginTop.value, 999.0f);
    EXPECT_TRUE(css.resolveStyle("p", "own200").hasMarginTop());
  }
  EXPECT_GT(refused, 0);
}

TEST_F(ChapterCss, EveryChapterOfABookGetsItsFile) {
  makeBook(2);
  CssParser css(dir_.path().string());
  for (int chapter = 0; chapter < 3; chapter++) {
    ASSERT_EQ(chapter_css::save(css, chapter, html(), {}), Result::Loaded) << chapter;
    ASSERT_EQ(chapter_css::load(css, chapter, html(), false), Result::Loaded) << chapter;
    EXPECT_TRUE(has(css, 1));
  }
}

// `:first-letter` is stored with two colons, which is longer than what the stylesheet says.
TEST_F(ChapterCss, TheLongestSelectorDoesNotSpoilTheFile) {
  const std::string pseudo = ":first-letter";
  makeBook(1,
           "<style>." + std::string(255 - pseudo.size(), 'x') + pseudo + "{font-size:2em}.own{margin-top:1em}</style>");
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}

// A new layout reads the rule file and nothing else.
TEST_F(ChapterCss, ANewLayoutReadsOnlyTheRuleFile) {
  makeBook(20, "<style>.own { margin-top: 1em; }</style>");
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  std::filesystem::remove(html());
  std::filesystem::remove(dir_.path() / "css_rules.cache");
  ASSERT_EQ(chapter_css::load(css, 0, html(), false), Result::Loaded);
  EXPECT_TRUE(has(css, 19));
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}

// One file serves both text directions.
TEST_F(ChapterCss, TheRuleFileHasBothTextDirections) {
  makeBook(1, "<style>.vrtl .own { margin-top: 2em; } .hltr .own { margin-top: 3em; }</style>");
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  EXPECT_FLOAT_EQ(css.resolveStyle("p", "own").marginTop.value, 3.0f);
  ASSERT_EQ(chapter_css::load(css, 0, html(), true), Result::Loaded);
  EXPECT_FLOAT_EQ(css.resolveStyle("p", "own").marginTop.value, 2.0f);
}

// New book rules must not leave a chapter with old ones.
TEST_F(ChapterCss, NewBookRulesReplaceTheRuleFiles) {
  makeBook(1);
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  EXPECT_FALSE(has(css, 1));
  makeBook(2);
  EXPECT_EQ(chapter_css::load(css, 0, html(), false), Result::Retry);
  ASSERT_EQ(layOut(css), Result::Loaded);
  EXPECT_TRUE(has(css, 1));
}

TEST_F(ChapterCss, ADamagedRuleFileIsMadeAgain) {
  makeBook(5);
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  const auto size = std::filesystem::file_size(css.chapterRulesPath(0));
  for (const size_t cut : {size_t{0}, size_t{1}, size_t{3}, size / 2, size - 1}) {
    SCOPED_TRACE(cut);
    std::filesystem::resize_file(css.chapterRulesPath(0), cut);
    ASSERT_EQ(layOut(css), Result::Loaded);
    EXPECT_TRUE(has(css, 4));
    EXPECT_EQ(std::filesystem::file_size(css.chapterRulesPath(0)), size);
  }
}

// Whichever card read fails, no chapter gets a part of its rules, its own <style> included.
TEST_F(ChapterCss, AFailedReadLoadsNoPartOfTheRules) {
  makeBook(3, "<style>.own { margin-top: 1em; }</style>");
  int failed = 0;
  for (int reads = 0; reads < 90; reads++) {
    SCOPED_TRACE(reads);
    std::filesystem::remove_all(dir_.path() / "chapter_css");
    CssParser css(dir_.path().string());
    HalFileTest::readsUntilFailure = reads;
    Result result = layOut(css);
    HalFileTest::readsUntilFailure = -1;
    if (result != Result::Loaded) {
      failed++;
      EXPECT_TRUE(css.empty());
      result = layOut(css);  // the next open
    }
    ASSERT_EQ(result, Result::Loaded);
    for (int i = 0; i < 3; i++) EXPECT_TRUE(has(css, i));
    EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
  }
  EXPECT_GT(failed, 0);
  EXPECT_LT(failed, 90);
}

TEST_F(ChapterCss, ABookWithoutACacheHasTheRulesOfTheChapter) {
  std::ofstream(html()) << "<html><head><style>.own { margin-top: 1em; }</style></head><body/></html>";
  CssParser css(dir_.path().string());
  ASSERT_EQ(layOut(css), Result::Loaded);
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}
