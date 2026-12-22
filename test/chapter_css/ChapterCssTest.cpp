// The CSS of a horizontal chapter on a heap of limited size.
#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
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
  ASSERT_EQ(chapter_css::load(css, html(), {}), Result::Loaded);
  for (int i = 0; i < 200; i++) EXPECT_TRUE(has(css, i)) << i;
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}

TEST_F(ChapterCss, TheFirstClassesHaveTheirRulesWhenNotAllFit) {
  makeBook(200, "<style>.own { margin-top: 1em; }</style>");
  CssParser css(dir_.path().string());
  fakeheap::limit = fakeheap::used + 72 * KB;
  const Result result = chapter_css::load(css, html(), {});
  const size_t left = fakeheap::left();
  fakeheap::limit = SIZE_MAX;
  EXPECT_FALSE(fakeheap::restarted);
  ASSERT_EQ(result, Result::Loaded);
  EXPECT_GE(left, chapter_css::MIN_FREE_HEAP);
  for (size_t i = 0; i < chapter_css::FEW_CLASSES; i++) EXPECT_TRUE(has(css, static_cast<int>(i))) << i;
  EXPECT_FALSE(has(css, 150));
  EXPECT_TRUE(css.resolveStyle("p", "").hasTextIndent());
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}

// On any heap: a chapter that opened with the rules of its first classes still opens, and a chapter that took more
// leaves the parser its room.
TEST_F(ChapterCss, MoreRulesNeverCostAChapter) {
  makeBook(300);
  int few = 0;
  int all = 0;
  for (size_t heap = 12 * KB; heap < 120 * KB; heap += KB) {
    SCOPED_TRACE(heap / KB);
    bool opensWithFew = false;
    size_t leftWithFew = 0;
    {
      CssParser css(dir_.path().string());
      fakeheap::limit = fakeheap::used + heap;
      CssClassFilter classes;
      collectHtmlClasses(html(), classes, chapter_css::FEW_CLASSES);
      opensWithFew = css.loadFromCache(&classes) && !css.loadCanRetry();
      leftWithFew = fakeheap::left();
      fakeheap::limit = SIZE_MAX;
    }
    CssParser css(dir_.path().string());
    fakeheap::limit = fakeheap::used + heap;
    const Result result = chapter_css::load(css, html(), {});
    const size_t left = fakeheap::left();
    fakeheap::limit = SIZE_MAX;
    EXPECT_FALSE(fakeheap::restarted);
    fakeheap::restarted = false;
    EXPECT_EQ(result == Result::Loaded, opensWithFew);
    if (result != Result::Loaded) continue;
    if (has(css, 200)) {
      all++;
      EXPECT_GE(left, chapter_css::MIN_FREE_HEAP);
    } else {
      few++;
      EXPECT_GE(left + 64, leftWithFew);
    }
  }
  EXPECT_GT(few, 0);
  EXPECT_GT(all, 0);
}

// Whichever card read fails, no chapter gets a part of its rules, its own <style> included.
TEST_F(ChapterCss, AFailedReadLoadsNoPartOfTheRules) {
  makeBook(3, "<style>.own { margin-top: 1em; }</style>");
  int failed = 0;
  for (int reads = 0; reads < 60; reads++) {
    SCOPED_TRACE(reads);
    CssParser css(dir_.path().string());
    HalFileTest::readsUntilFailure = reads;
    const Result result = chapter_css::load(css, html(), {});
    HalFileTest::readsUntilFailure = -1;
    if (result != Result::Loaded) {
      failed++;
      EXPECT_TRUE(css.empty());
      continue;
    }
    for (int i = 0; i < 3; i++) EXPECT_TRUE(has(css, i));
    EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
  }
  EXPECT_GT(failed, 0);
  EXPECT_LT(failed, 60);
}

TEST_F(ChapterCss, ABookWithoutACacheHasTheRulesOfTheChapter) {
  std::ofstream(html()) << "<html><head><style>.own { margin-top: 1em; }</style></head><body/></html>";
  CssParser css(dir_.path().string());
  ASSERT_EQ(chapter_css::load(css, html(), {}), Result::Loaded);
  EXPECT_TRUE(css.resolveStyle("p", "own").hasMarginTop());
}
