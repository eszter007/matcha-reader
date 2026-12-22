#include "VerticalTextSearch.h"

#include <Epub/VerticalSection.h>
#include <Utf8.h>

#include <algorithm>

#include "VerticalClipCells.h"

namespace verticalTextSearch {
namespace {

// Not compared: horizontal text has spaces between words that a vertical page leaves out.
bool skipped(const uint32_t cp) { return cp <= 0x20 || cp == 0xA0 || cp == 0x3000; }

// The compared codepoints of `text`, one by one.
class TextCursor {
 public:
  explicit TextCursor(const std::string_view text) : text_(text) {}
  bool next(uint32_t& cp) {
    while (pos_ < text_.size()) {
      cp = utf8DecodeAt(text_, pos_);
      if (!skipped(cp)) return true;
    }
    return false;
  }

 private:
  std::string_view text_;
  size_t pos_ = 0;
};

// Calls visit(codepoint, offset) for the compared codepoints of pages [first, last], in reading order,
// until it returns false. False when a page could not be read.
template <typename Visit>
bool forEachCodepoint(const VerticalSection& section, const int first, const int last, Visit&& visit) {
  for (int p = first; p <= last; p++) {
    const VerticalPage* page = section.getPage(p);
    if (!page) return false;
    VerticalCellOffsets offsets(*page);
    for (size_t i = 0; i < page->glyphs.size(); i++) {
      uint32_t start = 0;
      uint32_t codepoints = 0;
      if (!offsets.next(i, start, codepoints) || codepoints == 0) continue;
      const VerticalGlyph& g = page->glyphs[i];
      if (g.renderKind == VerticalGlyph::ListMarker) continue;
      if (g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun) {
        const std::string_view run = page->glyphTextStr(g);
        size_t pos = 0;
        for (uint32_t offset = start; offset < start + codepoints && pos < run.size(); offset++) {
          const uint32_t cp = utf8DecodeAt(run, pos);
          if (!skipped(cp) && !visit(cp, offset)) return true;
        }
      } else if (!skipped(g.codepoint) && !visit(static_cast<uint32_t>(g.codepoint), start)) {
        return true;
      }
    }
  }
  return true;
}

// Whether all of `text` starts at `start`; `end` is then where it ends.
Found matchesAt(const VerticalSection& section, const std::string_view text, const uint32_t start, uint32_t& end) {
  const auto first = section.getPageForVisibleTextOffset(start);
  if (!first) return Found::Unreadable;
  TextCursor cursor(text);
  uint32_t want = 0;
  if (!cursor.next(want)) return Found::No;
  bool started = false;
  bool matched = false;
  bool more = true;
  const bool read = forEachCodepoint(section, *first, section.pageCount - 1, [&](const uint32_t cp, const uint32_t at) {
    if (!started) {
      if (at < start) return true;
      if (at > start) return false;
      started = true;
    }
    if (cp != want) return false;
    end = at + 1;
    more = cursor.next(want);
    matched = !more;
    return more;
  });
  if (!read) return Found::Unreadable;
  return matched ? Found::Yes : Found::No;
}

}  // namespace

Found find(const VerticalSection& section, const std::string_view text, const uint32_t saved, Range& out) {
  if (section.pageCount == 0) return Found::Unreadable;
  // Places where the first PREFIX codepoints match are the candidates; the whole text is then compared
  // at the nearest ones.
  constexpr int PREFIX = 12;
  constexpr int MAX_CANDIDATES = 6;
  uint32_t prefix[PREFIX];
  int prefixLength = 0;
  {
    TextCursor cursor(text);
    while (prefixLength < PREFIX && cursor.next(prefix[prefixLength])) prefixLength++;
  }
  if (prefixLength == 0) return Found::No;
  uint8_t failure[PREFIX] = {};  // KMP: the longest proper border of prefix[0..i]
  for (int i = 1, k = 0; i < prefixLength; i++) {
    while (k > 0 && prefix[i] != prefix[k]) k = failure[k - 1];
    if (prefix[i] == prefix[k]) k++;
    failure[i] = static_cast<uint8_t>(k);
  }

  const auto distance = [saved](const uint32_t at) { return at > saved ? at - saved : saved - at; };
  uint32_t candidates[MAX_CANDIDATES];  // nearest first
  int candidateCount = 0;
  uint32_t ring[PREFIX];  // offsets of the codepoints matched so far
  int matched = 0;
  uint32_t seen = 0;
  const auto firstPage = section.getPageForVisibleTextOffset(saved > SEARCH_CODEPOINTS ? saved - SEARCH_CODEPOINTS : 0);
  const auto lastPage = section.getPageForVisibleTextOffset(saved + SEARCH_CODEPOINTS);
  if (!firstPage || !lastPage) return Found::Unreadable;
  const bool read = forEachCodepoint(section, *firstPage, *lastPage, [&](const uint32_t cp, const uint32_t at) {
    while (matched > 0 && cp != prefix[matched]) matched = failure[matched - 1];
    if (cp == prefix[matched]) matched++;
    ring[seen++ % PREFIX] = at;
    if (matched < prefixLength) return true;
    const uint32_t start = ring[(seen - prefixLength) % PREFIX];
    matched = failure[matched - 1];
    if (distance(start) > SEARCH_CODEPOINTS) return true;
    int i = std::min(candidateCount, MAX_CANDIDATES - 1);
    if (i == MAX_CANDIDATES - 1 && candidateCount == MAX_CANDIDATES && distance(candidates[i]) <= distance(start)) {
      return true;
    }
    for (; i > 0 && distance(candidates[i - 1]) > distance(start); i--) candidates[i] = candidates[i - 1];
    candidates[i] = start;
    candidateCount = std::min(candidateCount + 1, MAX_CANDIDATES);
    return true;
  });
  if (!read) return Found::Unreadable;

  for (int i = 0; i < candidateCount; i++) {
    Range range{candidates[i], 0};
    const Found found = matchesAt(section, text, range.start, range.end);
    if (found == Found::Unreadable) return found;
    if (found == Found::No) continue;
    // The text as far away on the other side is just as likely.
    const uint32_t d = distance(range.start);
    if (d > 0 && (range.start < saved || saved >= d)) {
      uint32_t end = 0;
      const Found other = matchesAt(section, text, range.start < saved ? saved + d : saved - d, end);
      if (other != Found::No) return other == Found::Yes ? Found::No : other;
    }
    out = range;
    return Found::Yes;
  }
  return Found::No;
}

Found correctRange(const VerticalSection& section, const std::string_view text, const bool textCut, Range& saved) {
  Range range;
  const Found found = find(section, text, saved.start, range);
  if (found != Found::Yes) return found;
  if (range.start == saved.start || textCut) {
    // An offset that lay after its text had its end there too.
    const uint32_t movedBack = saved.start > range.start ? saved.start - range.start : 0;
    range.end = std::max(range.end, saved.end - std::min(movedBack, saved.end));
  }
  saved = range;
  return found;
}

}  // namespace verticalTextSearch
