#pragma once

#include <Epub/FootnoteEntry.h>
#include <Epub/PageLink.h>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

class GfxRenderer;
class Page;
class PagedChapter;
struct VerticalPage;

// The links and footnotes of the page on screen, the footnotes of its chapter, and the list the
// footnote panel shows. The caller holds the render lock for everything except hrefAt(), which takes
// only the links mutex, so a tap on a link never waits for a render.
class ReaderPageLinks {
 public:
  explicit ReaderPageLinks(GfxRenderer& renderer) : renderer(renderer) {}

  // The page's links stop being tappable.
  void clearLinks();
  // clearLinks(), and the page has no footnotes.
  void clearPage();
  // Frees every list. Not while the footnote panel is open: it reads panelList().
  void release();

  // Takes both lists out of a horizontal page. The margins are where its text is drawn.
  void take(Page& page, int marginTop, int marginLeft);
  // Copies them out of a vertical page; without `touch` only the footnotes. A list that does not fit
  // in memory is left out.
  void collect(const VerticalPage& page, int fontId, int marginTop, int marginLeft, bool touch);
  // Lines beside the links of a vertical page.
  void draw(const VerticalPage& page, int fontId, int marginTop, int marginLeft) const;

  // Target of the link at a screen point, and whether it is a reference to a footnote. Any task, without the render
  // lock.
  bool hrefAt(int x, int y, char (&out)[FOOTNOTE_HREF_LEN], bool& note) const;
  // Margins of the page taken or collected last.
  int marginTop() const { return linkMarginTop; }
  int marginLeft() const { return linkMarginLeft; }

  void loadChapterNotes(const PagedChapter& chapter);
  size_t chapterNoteCount() const { return chapterNotes.size(); }
  bool hasNotes() const { return !chapterNotes.empty() || !pageNotes.empty(); }

  // Fills panelList() with the chapter's footnotes, or the page's when the chapter has no list. Returns
  // the entry to open at: the first one on `shownPage`, else the last one before it, else the first.
  // -1 when there are none or no memory for them. With `href`, the entry with that target, which is added when the
  // list does not have it.
  int buildPanelList(int shownPage, const char* href = nullptr);
  // Kept until the next buildPanelList() or release(): the panel holds a reference to it.
  const std::vector<FootnoteEntry>& panelList() const { return panelNotes; }

 private:
  GfxRenderer& renderer;
  // Links and margins: written under the render lock and the links mutex, read under either.
  std::vector<PageLink> links;
  int linkMarginLeft = 0;
  int linkMarginTop = 0;
  std::vector<FootnoteEntry> pageNotes;
  // From the section file, with the page each note is on.
  std::vector<std::pair<uint16_t, FootnoteEntry>> chapterNotes;
  std::vector<FootnoteEntry> panelNotes;
};
