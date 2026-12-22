// The reader asks the open chapter through PagedChapter; a vertical chapter must answer there as it
// does through its own class. Section has no host build here: only its place in the hierarchy is checked.
#include <Epub.h>
#include <Epub/PagedChapter.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "test/ScopedTempDir.h"

static_assert(std::is_base_of_v<PagedChapter, Section> && std::is_final_v<Section>);
static_assert(std::is_base_of_v<PagedChapter, VerticalSection> && std::is_final_v<VerticalSection>);

namespace {

// Pages of 10 columns of 10 cells.
ReaderRenderSpec smallPage() {
  ReaderRenderSpec spec;
  spec.viewportWidth = 400;
  spec.viewportHeight = 200;
  return spec;
}

// A note a few pages into the chapter.
std::string chapterWithNote() {
  std::string body = "<p>注";
  for (int i = 0; i < 300; i++) body += "あ";
  body += "</p><p id=\"n1\">注の本文</p>";
  return "<html><head><title>t</title></head><body>" + body + "</body></html>";
}

class PagedChapterTest : public testing::Test {
 protected:
  void SetUp() override {
    epub = std::make_shared<Epub>();
    epub->cachePath = dir.path().string();
    epub->html = chapterWithNote();
    styles = std::make_unique<CssParser>(epub->cachePath);
    epub->css = styles.get();
    section = std::make_unique<VerticalSection>(epub, 0, renderer);
  }

  ScopedTempDir dir;
  GfxRenderer renderer;
  std::shared_ptr<Epub> epub;
  std::unique_ptr<CssParser> styles;
  std::unique_ptr<VerticalSection> section;
};

TEST_F(PagedChapterTest, ALaidOutChapterAnswersAsItsOwnClass) {
  ASSERT_TRUE(section->createSectionFile(smallPage()));
  const PagedChapter& chapter = *section;

  ASSERT_GT(section->pageCount, 2);
  EXPECT_EQ(chapter.pageCount, section->pageCount);
  EXPECT_FALSE(chapter.isBuilding());
  EXPECT_FALSE(chapter.mayHaveMorePages());
  EXPECT_EQ(chapter.estimatedTotalPages(), section->pageCount);
  EXPECT_GT(chapter.visibleChars, 300u);
  EXPECT_EQ(chapter.visibleChars, section->visibleChars);
  EXPECT_EQ(chapter.readableChars, section->readableChars);

  std::vector<int> pages;
  chapter.findAnchorPages({"n1", "missing"}, pages);
  const auto notePage = section->getPageForAnchor("n1");
  ASSERT_TRUE(notePage.has_value());
  EXPECT_GE(*notePage, 2);
  EXPECT_EQ(pages, (std::vector<int>{*notePage, -1}));
}

TEST_F(PagedChapterTest, AChapterInTheMiddleOfItsBuildSaysSo) {
  ASSERT_TRUE(section->startBuild(smallPage()));
  const PagedChapter& chapter = *section;
  EXPECT_TRUE(chapter.isBuilding());
  EXPECT_TRUE(chapter.mayHaveMorePages());

  VerticalSection::BuildStep step;
  while ((step = section->buildSomeMore(0)) == VerticalSection::BuildStep::InProgress) {
  }
  ASSERT_EQ(step, VerticalSection::BuildStep::Done);
  EXPECT_FALSE(chapter.isBuilding());
  EXPECT_FALSE(chapter.mayHaveMorePages());
  EXPECT_EQ(chapter.pageCount, section->pageCount);
}

}  // namespace
