#include <Arduino.h>
#include <Epub/PagedChapter.h>
#include <GfxRenderer.h>
#include <StaticMutex.h>
#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "ReaderPageLinks.h"
#include "TestPages.h"

namespace {

constexpr int FONT = 1;
constexpr int TOP = 20;
constexpr int LEFT = 10;

FootnoteEntry note(const char* number, const char* href) {
  FootnoteEntry entry;
  snprintf(entry.number, sizeof(entry.number), "%s", number);
  entry.href = href;
  return entry;
}

struct FakeChapter final : PagedChapter {
  std::vector<std::pair<uint16_t, FootnoteEntry>> notes;
  bool isBuilding() const override { return false; }
  bool mayHaveMorePages() const override { return false; }
  uint16_t estimatedTotalPages() const override { return 0; }
  std::optional<uint32_t> getVisibleTextOffsetForPage(int) const override { return std::nullopt; }
  std::optional<int> getPageForVisibleTextOffset(uint32_t, bool) const override { return std::nullopt; }
  std::optional<int> findAnchor(const std::string&) const override { return std::nullopt; }
  void findAnchorPages(const std::vector<std::string>&, std::vector<int>&) const override {}
  bool loadSectionFootnotes(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) const override {
    out = notes;
    return true;
  }
};

// verticalPage() with its second and third character linked to a note.
VerticalPage linkedVerticalPage() {
  VerticalPage page = verticalPage();
  VerticalPageLink link;
  link.id = 1;
  link.entry = note("1", "notes.xhtml#a");
  page.links.push_back(link);
  page.glyphs[1].linkId = 1;
  page.glyphs[2].linkId = 1;
  return page;
}

class ReaderPageLinksTest : public testing::Test {
 protected:
  void SetUp() override { ESP = {}; }
  void TearDown() override { ESP = {}; }

  std::string hrefAt(const int x, const int y) const {
    char href[FOOTNOTE_HREF_LEN];
    bool note = false;
    if (!links.hrefAt(x, y, href, note)) return "";
    return note ? std::string("note ") + href : href;
  }
  void takeLinkedPage() {
    Page page = horizontalPage();
    page.addFootnote("1", "notes.xhtml#a");
    page.addLink("notes.xhtml#a", 100, 50, 40, 16);
    links.take(page, TOP, LEFT);
  }

  GfxRenderer renderer;
  ReaderPageLinks links{renderer};
};

TEST_F(ReaderPageLinksTest, TakesTheListsOfAHorizontalPage) {
  EXPECT_FALSE(links.hasNotes());
  takeLinkedPage();
  EXPECT_TRUE(links.hasNotes());
  EXPECT_EQ(hrefAt(115, 75), "notes.xhtml#a");
  EXPECT_EQ(hrefAt(115, 120), "");
  EXPECT_EQ(links.marginTop(), TOP);
  EXPECT_EQ(links.marginLeft(), LEFT);

  links.clearLinks();
  EXPECT_EQ(hrefAt(115, 75), "");
  EXPECT_TRUE(links.hasNotes());
  links.clearPage();
  EXPECT_FALSE(links.hasNotes());
}

TEST_F(ReaderPageLinksTest, CollectsTheListsOfAVerticalPage) {
  links.collect(linkedVerticalPage(), FONT, TOP, LEFT, /*touch=*/true);
  EXPECT_TRUE(links.hasNotes());
  EXPECT_EQ(hrefAt(212, 30), "notes.xhtml#a");
  EXPECT_EQ(hrefAt(212, 44), "notes.xhtml#a");
  EXPECT_EQ(hrefAt(212, 70), "");
  links.collect(verticalPage(), FONT, TOP, LEFT, /*touch=*/true);
  EXPECT_FALSE(links.hasNotes());
  EXPECT_EQ(hrefAt(212, 30), "");
}

TEST_F(ReaderPageLinksTest, DrawsALineBesideTheLinkedCharacters) {
  links.draw(verticalPage(), FONT, TOP, LEFT);
  EXPECT_TRUE(renderer.lines.empty());
  links.draw(linkedVerticalPage(), FONT, TOP, LEFT);
  EXPECT_EQ(renderer.lines, (std::vector<GfxRenderer::Line>{{208, 28, 208, 43}}));
}

TEST_F(ReaderPageLinksTest, WithoutTouchOnlyTheFootnotesAreCollected) {
  links.collect(linkedVerticalPage(), FONT, TOP, LEFT, /*touch=*/false);
  EXPECT_TRUE(links.hasNotes());
  EXPECT_EQ(hrefAt(212, 30), "");
}

TEST_F(ReaderPageLinksTest, AListThatDoesNotFitIsLeftOut) {
  ESP.maxAlloc = 4 * 1024;
  links.collect(linkedVerticalPage(), FONT, TOP, LEFT, /*touch=*/true);
  EXPECT_FALSE(links.hasNotes());
  EXPECT_EQ(hrefAt(212, 30), "");
}

TEST_F(ReaderPageLinksTest, EveryChangeOfTheLinksTakesTheirMutex) {
  const auto locked = [](const auto& change) {
    const int before = StaticMutex::taken;
    change();
    return StaticMutex::taken - before;
  };
  EXPECT_EQ(locked([&] { takeLinkedPage(); }), 1);
  EXPECT_EQ(locked([&] { hrefAt(115, 75); }), 1);
  EXPECT_EQ(locked([&] { links.clearLinks(); }), 1);
  EXPECT_EQ(locked([&] { links.clearPage(); }), 1);
  EXPECT_EQ(locked([&] { links.release(); }), 1);
  // Cleared, the margins, then the links.
  EXPECT_EQ(locked([&] { links.collect(linkedVerticalPage(), FONT, TOP, LEFT, true); }), 3);
}

TEST_F(ReaderPageLinksTest, ThePanelOpensAtTheNoteNearestThePage) {
  FakeChapter chapter;
  chapter.notes = {{2, note("1", "a")}, {4, note("2", "b")}, {4, note("3", "c")}, {7, note("4", "d")}};
  links.loadChapterNotes(chapter);
  EXPECT_EQ(links.chapterNoteCount(), 4u);
  EXPECT_EQ(links.buildPanelList(4), 1);  // the first one on the page
  EXPECT_EQ(links.buildPanelList(6), 2);  // the last one passed
  EXPECT_EQ(links.buildPanelList(0), 0);  // none passed yet
  ASSERT_EQ(links.panelList().size(), 4u);
  EXPECT_EQ(links.panelList()[3].href, "d");
}

TEST_F(ReaderPageLinksTest, ThePanelFallsBackToTheNotesOfThePage) {
  EXPECT_EQ(links.buildPanelList(3), -1);
  takeLinkedPage();
  EXPECT_EQ(links.buildPanelList(3), 0);
  ASSERT_EQ(links.panelList().size(), 1u);
  EXPECT_EQ(links.panelList()[0].href, "notes.xhtml#a");
}

TEST_F(ReaderPageLinksTest, ThePanelDoesNotOpenWithoutMemory) {
  FakeChapter chapter;
  chapter.notes = {{2, note("1", "a")}};
  links.loadChapterNotes(chapter);
  ESP.maxAlloc = 4 * 1024;
  EXPECT_EQ(links.buildPanelList(2), -1);
  EXPECT_TRUE(links.panelList().empty());
  ESP = {};
  ESP.freeHeap = 4 * 1024;
  EXPECT_EQ(links.buildPanelList(2), -1);
  links.clearPage();
  links.release();
  ESP = {};
  EXPECT_EQ(links.buildPanelList(2), -1);
  EXPECT_EQ(links.chapterNoteCount(), 0u);
}

TEST_F(ReaderPageLinksTest, ANoteReferenceIsToldFromOtherLinks) {
  Page page = horizontalPage();
  page.addLink("notes.xhtml#a", 100, 50, 40, 16, true);
  links.take(page, TOP, LEFT);
  EXPECT_EQ(hrefAt(115, 75), "note notes.xhtml#a");
  VerticalPage vertical = linkedVerticalPage();
  vertical.links[0].note = true;
  links.collect(vertical, FONT, TOP, LEFT, true);
  EXPECT_EQ(hrefAt(212, 30), "note notes.xhtml#a");
}

TEST_F(ReaderPageLinksTest, ThePanelOpensAtTheTappedNote) {
  FakeChapter chapter;
  chapter.notes = {{1, note("1", "a")}, {2, note("2", "b")}, {2, note("3", "c")}, {5, note("1", "a")}};
  links.loadChapterNotes(chapter);
  EXPECT_EQ(links.buildPanelList(2, "c"), 2);
  EXPECT_EQ(links.buildPanelList(1, "a"), 0);
  EXPECT_EQ(links.buildPanelList(5, "a"), 3);  // the reference on this page
  EXPECT_EQ(links.buildPanelList(2, "a"), 0);
  // Not in the list: added at its end.
  EXPECT_EQ(links.buildPanelList(2, "d"), 4);
  ASSERT_EQ(links.panelList().size(), 5u);
  EXPECT_EQ(links.panelList()[4].href, "d");
}

TEST_F(ReaderPageLinksTest, TheTappedNoteOpensWithoutAChapterList) {
  EXPECT_EQ(links.buildPanelList(3, "x"), 0);
  EXPECT_EQ(links.panelList()[0].href, "x");
  takeLinkedPage();
  EXPECT_EQ(links.buildPanelList(3, "notes.xhtml#a"), 0);
  EXPECT_EQ(links.panelList().size(), 1u);
  ESP.maxAlloc = 1024;
  EXPECT_EQ(links.buildPanelList(3, "notes.xhtml#a"), -1);
}

}  // namespace
