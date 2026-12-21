#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace VisibleTextUtils {

inline bool equalsTag(const std::string_view name, const std::string_view tag) {
  if (name.size() != tag.size()) return false;
  for (std::size_t i = 0; i < name.size(); i++) {
    const char c = name[i] >= 'A' && name[i] <= 'Z' ? static_cast<char>(name[i] + ('a' - 'A')) : name[i];
    if (c != tag[i]) return false;
  }
  return true;
}

inline bool isNonVisibleElement(const std::string_view name) {
  return equalsTag(name, "head") || equalsTag(name, "style") || equalsTag(name, "script") || equalsTag(name, "title") ||
         equalsTag(name, "rp");
}

// The subtrees left out of visibleTextOffset: the HTML hidden attribute and the page numbers of the
// printed book. Every counter that produces or consumes those offsets -- the horizontal parser, the
// vertical extractor, the KOSync XPath resolver and the reverse streamer -- has to agree, or an anchor
// drifts by the length of the skipped text. Attribute names are case-insensitive in HTML; values are
// compared exactly, as ChapterHtmlSlimParser does, since it produces the offsets the rest is measured
// against.

// role="doc-pagebreak" or epub:type="pagebreak".
inline bool isPageBreakAttribute(const std::string_view name, const std::string_view value) {
  return (equalsTag(name, "role") && value == "doc-pagebreak") ||
         (equalsTag(name, "epub:type") && value == "pagebreak");
}

inline bool isSkippedSubtreeAttribute(const std::string_view name, const std::string_view value) {
  return equalsTag(name, "hidden") || isPageBreakAttribute(name, value);
}

// The same rules over an expat attribute list.
inline bool skipsSubtree(const char* const* atts) {
  for (int i = 0; atts && atts[i] && atts[i + 1]; i += 2) {
    if (isSkippedSubtreeAttribute(atts[i], atts[i + 1])) return true;
  }
  return false;
}

inline bool isPageBreak(const char* const* atts) {
  for (int i = 0; atts && atts[i] && atts[i + 1]; i += 2) {
    if (isPageBreakAttribute(atts[i], atts[i + 1])) return true;
  }
  return false;
}

// The reader's character count: every visible codepoint except whitespace. Furigana (<rt>) is
// left out by the callers. Both parsers must apply this alike, as with the offsets above.
inline bool isReadableCodepoint(const uint32_t cp) {
  return cp != ' ' && cp != '\t' && cp != '\n' && cp != '\r' && cp != 0x00A0 && cp != 0x3000;
}

}  // namespace VisibleTextUtils
