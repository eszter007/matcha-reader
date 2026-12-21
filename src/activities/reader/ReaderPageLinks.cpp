#include "ReaderPageLinks.h"

#include <Arduino.h>
#include <Epub/Page.h>
#include <Epub/PagedChapter.h>
#include <Epub/VerticalParsedText.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <StaticMutex.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <numeric>

#include "VerticalClipCells.h"

namespace {
// Guards the page links and their margins: the render task refills them with each page, and a tap
// reads them on the main loop without waiting for a render. One reader is open at a time.
StaticMutex linksMutex;
using LinksLock = std::lock_guard<StaticMutex>;

// Kept free beside a list, for what runs next to it.
constexpr size_t HEADROOM = 4 * 1024;

const PageLink* linkAtPoint(const std::vector<PageLink>& links, const int x, const int y, const int marginLeft,
                            const int marginTop) {
  // Finger slop, plus a floor on the target width: a note marker is often a single superscript
  // digit only a few pixels wide. Only the slop grows it vertically: taps on the
  // lines above and below still reach the page-turn zones, and in vertical text a one-character
  // link is a full character tall.
  constexpr int TOUCH_SLOP = 6;
  constexpr int MIN_TOUCH_WIDTH = 28;
  const int pageX = x - marginLeft;
  const int pageY = y - marginTop;
  const auto it = std::find_if(links.begin(), links.end(), [pageX, pageY](const PageLink& link) {
    return link.contains(pageX, pageY, TOUCH_SLOP, MIN_TOUCH_WIDTH);
  });
  return it != links.end() ? &*it : nullptr;
}
}  // namespace

void ReaderPageLinks::clearLinks() {
  const LinksLock guard(linksMutex);
  links.clear();
}

void ReaderPageLinks::clearPage() {
  clearLinks();
  pageNotes.clear();
}

void ReaderPageLinks::release() {
  std::vector<FootnoteEntry>().swap(pageNotes);
  std::vector<std::pair<uint16_t, FootnoteEntry>>().swap(chapterNotes);
  std::vector<FootnoteEntry>().swap(panelNotes);
  const LinksLock guard(linksMutex);
  std::vector<PageLink>().swap(links);
}

void ReaderPageLinks::take(Page& page, const int marginTop, const int marginLeft) {
  pageNotes = std::move(page.footnotes);
  if (!pageNotes.empty()) {
    LOG_DBG("ERS", "Page footnotes: %u (first '%s')", static_cast<unsigned>(pageNotes.size()), pageNotes[0].number);
  }
  const LinksLock guard(linksMutex);
  links = std::move(page.links);
  linkMarginLeft = marginLeft;
  linkMarginTop = marginTop;
}

void ReaderPageLinks::collect(const VerticalPage& page, const int fontId, const int marginTop, const int marginLeft,
                              const bool touch) {
  clearPage();
  if (page.links.empty()) return;
  const auto fits = [](const size_t bytes) { return ESP.getMaxAllocHeap() >= bytes + HEADROOM; };
  if (fits(page.links.size() * (sizeof(FootnoteEntry) + FOOTNOTE_HREF_LEN))) {
    pageNotes.reserve(page.links.size());
    for (const VerticalPageLink& link : page.links) {
      if (link.entry.number[0] != '\0') pageNotes.push_back(link.entry);
    }
  }
  if (!touch) return;

  {
    const LinksLock guard(linksMutex);
    linkMarginTop = marginTop;
    linkMarginLeft = marginLeft;
  }
  // An SD font measures a sideways run as 0 until its advances are loaded.
  for (const VerticalGlyph& g : page.glyphs) {
    if (g.linkId == 0 || g.renderKind != VerticalGlyph::RotatedRun) continue;
    renderer.ensureSdCardFontReady(fontId, page.glyphTextStr(g).c_str(), static_cast<uint8_t>(1u << (g.style & 0x03)));
  }
  // One rectangle per column of a link.
  size_t spans = 0;
  forEachVerticalLinkSpan(renderer, page, fontId, 0, 0, &spans,
                          [](void* ctx, const VerticalLinkSpan&) { ++*static_cast<size_t*>(ctx); });
  spans = std::min<size_t>(spans, MAX_LINKS_PER_PAGE);
  if (spans > links.capacity() && !fits(spans * sizeof(PageLink))) {
    LOG_ERR("ERS", "Page links need %u bytes, maxAlloc=%u; not tappable",
            static_cast<unsigned>(spans * sizeof(PageLink)), ESP.getMaxAllocHeap());
    return;
  }
  const LinksLock guard(linksMutex);
  links.reserve(spans);
  forEachVerticalLinkSpan(renderer, page, fontId, 0, 0, &links, [](void* ctx, const VerticalLinkSpan& span) {
    auto& links = *static_cast<std::vector<PageLink>*>(ctx);
    if (links.size() >= MAX_LINKS_PER_PAGE) return;
    PageLink& link = links.emplace_back();
    snprintf(link.href, sizeof(link.href), "%s", span.link->entry.href.c_str());
    link.x = static_cast<int16_t>(span.x);
    link.y = static_cast<int16_t>(span.y);
    link.width = span.width;
    link.height = span.height;
  });
}

void ReaderPageLinks::draw(const VerticalPage& page, const int fontId, const int marginTop,
                           const int marginLeft) const {
  if (page.links.empty()) return;
  forEachVerticalLinkSpan(
      renderer, page, fontId, marginLeft, marginTop, &renderer, [](void* ctx, const VerticalLinkSpan& span) {
        // Left of the column, the side furigana and emphasis marks leave free.
        const int lineX = std::max(0, span.x - 2);
        static_cast<GfxRenderer*>(ctx)->drawLine(lineX, span.y, lineX, span.y + span.height - 1, true);
      });
}

bool ReaderPageLinks::hrefAt(const int x, const int y, char (&out)[FOOTNOTE_HREF_LEN]) const {
  const LinksLock guard(linksMutex);
  const auto* link = linkAtPoint(links, x, y, linkMarginLeft, linkMarginTop);
  if (!link || link->href[0] == '\0') return false;
  snprintf(out, sizeof(out), "%s", link->href);
  return true;
}

void ReaderPageLinks::loadChapterNotes(const PagedChapter& chapter) { chapter.loadSectionFootnotes(chapterNotes); }

int ReaderPageLinks::buildPanelList(const int shownPage) {
  panelNotes.clear();
  const auto fits = [](const size_t entries, const size_t hrefBytes) {
    const size_t tableBytes = entries * sizeof(FootnoteEntry);
    if (ESP.getMaxAllocHeap() >= tableBytes + HEADROOM && ESP.getFreeHeap() >= tableBytes + hrefBytes + HEADROOM) {
      return true;
    }
    LOG_ERR("ERS", "Link panel needs %u bytes, maxAlloc=%u; not opened", static_cast<unsigned>(tableBytes + hrefBytes),
            ESP.getMaxAllocHeap());
    return false;
  };
  if (chapterNotes.empty()) {
    if (pageNotes.empty() || !fits(pageNotes.size(), pageNotes.size() * FOOTNOTE_HREF_LEN)) return -1;
    panelNotes = pageNotes;
    return 0;
  }
  const size_t hrefBytes =
      std::accumulate(chapterNotes.begin(), chapterNotes.end(), size_t{0},
                      [](const size_t n, const auto& note) { return n + note.second.href.capacity() + 16; });
  if (!fits(chapterNotes.size(), hrefBytes)) return -1;
  panelNotes.reserve(chapterNotes.size());
  int lastBefore = -1;
  int onPage = -1;
  for (size_t i = 0; i < chapterNotes.size(); i++) {
    const auto& [page, note] = chapterNotes[i];
    if (onPage < 0 && page == shownPage) onPage = static_cast<int>(i);
    if (page < shownPage) lastBefore = static_cast<int>(i);
    panelNotes.push_back(note);
  }
  return onPage >= 0 ? onPage : std::max(lastBefore, 0);
}
