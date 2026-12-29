#pragma once

#include <Utf8.h>
#include <strings.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "VisibleTextUtils.h"
#include "css/CssSelector.h"
#include "htmlEntities.h"

// Rules for chapter HTML that the horizontal (ChapterHtmlSlimParser) and the vertical reader
// (VerticalSection) share.
namespace parser_rules {

// Hard cap on the number of anchor IDs recorded per chapter. Legitimate navigation
// anchors (TOC entries, footnotes, cross-references) rarely exceed a few hundred per
// chapter. A runaway count usually means a converter injected machine-generated IDs on
// every text fragment (e.g. Kobo KePub spans). The cap prevents unbounded heap growth
// on resource-constrained devices (~380KB heap). TOC anchors bypass this cap.
inline constexpr size_t MAX_ANCHORS_PER_CHAPTER = 1024;

// Whether the id of a `tag` element is kept as a link target, with `recorded` ids kept so far. Not on a
// <span>: converters (Kobo KePub, Calibre) put one on every text fragment, thousands per chapter. The reader looks
// up a link to one in the chapter's HTML (AnchorTextOffset.h). Ids that the table of contents links to are always
// kept.
inline bool keepsAnchor(const char* tag, const char* id, const size_t recorded,
                        const std::vector<std::string>& tocAnchors) {
  return (strcasecmp(tag, "span") != 0 && recorded < MAX_ANCHORS_PER_CHAPTER) ||
         std::find(tocAnchors.begin(), tocAnchors.end(), id) != tocAnchors.end();
}

inline constexpr const char* HEADER_TAGS[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
// Besides the headers, the tags that start a new paragraph. A tag added here counts in both readers and
// changes their saved pages: raise SECTION_FILE_VERSION and VSECTION_FILE_VERSION with it.
// HTML5 sectioning/grouping tags (aside, section, ...) are block-level in every browser and
// publishers hang block CSS on them (e.g. <aside class="box"> with border+padding for call-out
// boxes). As inline tags they would lose their margins, borders and text-align.
inline constexpr const char* BLOCK_TAGS[] = {"p",     "li",      "div",     "br",     "blockquote", "ol", "ul",
                                             "aside", "section", "article", "figure", "figcaption", "pre"};
// The BLOCK_TAGS that the vertical reader does not treat as paragraphs:
// br: the vertical reader adds a line break inside the paragraph.
inline constexpr const char* HORIZONTAL_ONLY_BLOCK_TAGS[] = {"br"};

// Inline tags that set bold or italic text, and the tags of an image.
inline constexpr const char* BOLD_TAGS[] = {"b", "strong"};
inline constexpr const char* ITALIC_TAGS[] = {"i", "em"};
inline constexpr const char* IMAGE_TAGS[] = {"img", "image"};

// Whether `name` is one of `tags`. Upper and lower case count as the same here.
template <size_t N>
bool isTagIn(const char* name, const char* const (&tags)[N]) {
  return std::any_of(std::begin(tags), std::end(tags), [name](const char* tag) { return strcasecmp(name, tag) == 0; });
}

inline bool isVerticalBlockTag(const char* name) {
  return isTagIn(name, HEADER_TAGS) || (isTagIn(name, BLOCK_TAGS) && !isTagIn(name, HORIZONTAL_ONLY_BLOCK_TAGS));
}

// Whether display: block puts this element on lines of its own. The others are blocks already, have no text of their
// own or are laid out by their own rules (tables, ruby, images).
inline bool canHaveOwnLines(const char* name) {
  constexpr const char* OTHER_TAGS[] = {"html", "body", "hr",    "svg", "ruby", "rt",
                                        "rp",   "rb",   "table", "tr",  "td",   "th"};
  return !isTagIn(name, HEADER_TAGS) && !isTagIn(name, BLOCK_TAGS) && !isTagIn(name, IMAGE_TAGS) &&
         !isTagIn(name, OTHER_TAGS);
}

// Whether the left and right margin and padding of this element are space inside a line.
inline bool canHaveInlineSpace(const char* name) {
  constexpr const char* TEXT_TAGS[] = {"span", "a", "b", "strong", "i", "em", "u", "cite", "small", "big", "font"};
  return isTagIn(name, TEXT_TAGS);
}

// Whether the CSS font-size of this element is ignored. On <html> and <body> the book states the size of its body text,
// and that is the reader's font size here: applied on top of it, `body { font-size: 0.8em }` would make the whole book
// smaller than the size the user chose. Every font-size inside still applies.
inline bool isRootFontSize(const char* name) { return strcasecmp(name, "body") == 0 || strcasecmp(name, "html") == 0; }

// The white space of HTML text that collapses to one space (XML allows no form feed).
inline bool isHtmlSpace(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// An attribute's value, or null. `atts` are expat's names and values in turn, ending with a null.
// Attribute names ignore case in HTML: HREF= is href=.
inline const char* attribute(const char* const* atts, const char* name) {
  for (int i = 0; atts && atts[i]; i += 2) {
    if (strcasecmp(atts[i], name) == 0) return atts[i + 1];
  }
  return nullptr;
}

// The file an <img> or <image> shows: its src, else its first href or xlink:href (SVG). Null without one.
inline const char* imageSource(const char* const* atts) {
  const char* href = nullptr;
  for (int i = 0; atts && atts[i]; i += 2) {
    if (strcasecmp(atts[i], "src") == 0 && atts[i + 1][0] != '\0') return atts[i + 1];
    if (!href && (strcasecmp(atts[i], "href") == 0 || strcasecmp(atts[i], "xlink:href") == 0)) href = atts[i + 1];
  }
  return href;
}

// Calls visit(name) for each class name of the element, split at white space as the CSS rules split them.
template <typename Visit>
void forEachClass(const char* const* atts, Visit&& visit) {
  for (int i = 0; atts && atts[i]; i += 2) {
    if (strcasecmp(atts[i], "class") == 0) CssSelector::forEachClassName(atts[i + 1], visit);
  }
}

// Whether the element has class `name`. Case is ignored, as in the vertical reader's CSS rules.
inline bool hasClass(const char* const* atts, const std::string_view name) {
  bool found = false;
  forEachClass(atts, [&](const std::string_view cls) {
    found = found || (cls.size() == name.size() && strncasecmp(cls.data(), name.data(), name.size()) == 0);
  });
  return found;
}

// Whether the class of an image marks it as a gaiji: a picture of a rare character inside the text. Books name the
// class gaiji, or add to it (gaiji-line, gaiji01, img_gaiji). A longer word such as gaijin does not count.
inline bool isGaiji(const char* const* atts) {
  const char* value = attribute(atts, "class");
  const std::string_view classAttr = value ? value : "";
  static constexpr std::string_view GAIJI = "gaiji";
  const auto isLetter = [](const char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
  for (size_t at = 0; at + GAIJI.size() <= classAttr.size(); ++at) {
    const size_t end = at + GAIJI.size();
    if (strncasecmp(classAttr.data() + at, GAIJI.data(), GAIJI.size()) == 0 &&
        (at == 0 || !isLetter(classAttr[at - 1])) && (end == classAttr.size() || !isLetter(classAttr[end])))
      return true;
  }
  return false;
}

// The text of an entity reference that expat hands over unexpanded (an HTML name such as &nbsp;): its value,
// or the reference itself when the name is unknown. Both readers lay it out and count it in text offsets.
// Empty for anything that is not a reference.
inline std::string_view entityText(const char* s, const size_t len) {
  if (len < 3 || s[0] != '&' || s[len - 1] != ';') return {};
  const char* known = lookupHtmlEntity(s, len);
  return known ? std::string_view(known) : std::string_view(s, len);
}

// Character data as both readers count it for text offsets: one for each codepoint. `readable` leaves out
// what the reader's character count leaves out (VisibleTextUtils::isReadableCodepoint). UTF-8, as expat gives it.
struct TextCount {
  uint32_t codepoints = 0;
  uint32_t readable = 0;
};
inline TextCount countText(const char* s, const size_t len) {
  TextCount count;
  const auto* p = reinterpret_cast<const unsigned char*>(s);
  const auto* end = p + len;
  while (p < end) {
    count.codepoints++;
    if (VisibleTextUtils::isReadableCodepoint(utf8NextCodepoint(&p))) count.readable++;
  }
  return count;
}

}  // namespace parser_rules
