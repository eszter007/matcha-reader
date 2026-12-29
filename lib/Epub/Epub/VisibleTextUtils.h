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
// printed book. ChapterHtmlReader produces the offsets for both layouts. The KOSync XPath resolver
// has to agree with it, or an anchor drifts by the length of the skipped text; it does not
// know the book's CSS and counts what display: none hides. Attribute names are case-insensitive in HTML; values are
// compared exactly.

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

// Which text counts toward a visible-text offset, for a reader that is not a ChapterHtmlReader. Takes expat's own
// element names and attributes.
class Scope {
 public:
  void enterElement(const char* name, const char* const* atts) {
    if (equalsTag(name, "body")) insideBody = true;
    if (insideBody && (hiddenDepth > 0 || isNonVisibleElement(name) || skipsSubtree(atts))) hiddenDepth++;
  }

  void leaveElement(const char* name) {
    if (hiddenDepth > 0) hiddenDepth--;
    if (equalsTag(name, "body")) insideBody = false;
  }

  bool inBody() const { return insideBody; }
  bool counts() const { return insideBody && hiddenDepth == 0; }

 private:
  bool insideBody = false;
  uint16_t hiddenDepth = 0;
};

// The reader's character count: every visible codepoint except whitespace. Furigana (<rt>) is
// left out by the callers.
inline bool isReadableCodepoint(const uint32_t cp) {
  return cp != ' ' && cp != '\t' && cp != '\n' && cp != '\r' && cp != 0x00A0 && cp != 0x3000;
}

// The width of a white space character in eighths of an em, or -1 for any other character.
inline int spaceEighths(const uint32_t cp) {
  switch (cp) {
    case 0x2001:
    case 0x2003:
    case 0x3000:
      return 8;
    case 0x2000:
    case 0x2002:
    case 0x2007:
      return 4;
    case 0x2004:
      return 3;
    case ' ':
    case '\t':
    case '\n':
    case '\r':
    case 0xA0:
    case 0x2005:
    case 0x2008:
    case 0x205F:
      return 2;
    case 0x2006:
    case 0x2009:
    case 0x200A:
    case 0x202F:
      return 1;
    case 0x200B:
    case 0x2060:
    case 0xFEFF:
      return 0;
    default:
      return -1;
  }
}

}  // namespace VisibleTextUtils
