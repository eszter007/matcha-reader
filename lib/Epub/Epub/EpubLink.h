#pragma once

#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string_view>

#include "FootnoteEntry.h"
#include "ParserRules.h"

// What counts as a link inside the book, and the label it gets in the Links and footnotes list.
// Shared by the horizontal and the vertical chapter parser.
namespace epub_link {

inline bool isInternal(const char* href) {
  if (!href || href[0] == '\0') return false;
  static constexpr const char* EXTERNAL_SCHEMES[] = {"http://", "https://", "mailto:", "ftp://", "tel:", "javascript:"};
  return std::none_of(std::begin(EXTERNAL_SCHEMES), std::end(EXTERNAL_SCHEMES),
                      [href](const char* scheme) { return strncmp(href, scheme, strlen(scheme)) == 0; });
}

// Adds link text to `label`, which holds `len` bytes; returns the new length. The text can arrive in
// several pieces ("Chapter " then "II"), so whitespace runs fold to one space here and
// trimLabel() cuts the ends: "[ 12 ]" -> "12", "Chapter II" stays "Chapter II".
inline int appendLabel(char (&label)[FOOTNOTE_NUMBER_LEN], int len, const char* text, const int textLen) {
  for (int i = 0; i < textLen && len < FOOTNOTE_NUMBER_LEN - 1; ++i) {
    const char c = text[i];
    if (c == ' ' || c == '\r' || c == '\n' || c == '\t') {
      if (len > 0 && label[len - 1] != ' ') label[len++] = ' ';
    } else if (!(c == '[' && len == 0)) {
      label[len++] = c;
    }
  }
  label[len] = '\0';
  return len;
}

// Cuts the trailing spaces and brackets, and a character the buffer holds only a part of.
inline void trimLabel(char (&label)[FOOTNOTE_NUMBER_LEN]) {
  int len = utf8SafeTruncateBuffer(label, static_cast<int>(strnlen(label, FOOTNOTE_NUMBER_LEN - 1)));
  while (len > 0 && (label[len - 1] == ' ' || label[len - 1] == ']')) --len;
  label[len] = '\0';
}

// Whether an epub:type or role attribute of the element has one of `words`.
template <size_t N>
bool hasSemantic(const char* const* atts, const char* const (&words)[N]) {
  bool found = false;
  for (const char* name : {"epub:type", "role"}) {
    const char* value = parser_rules::attribute(atts, name);
    CssSelector::forEachClassName(value ? value : "", [&](const std::string_view word) {
      found = found || std::any_of(std::begin(words), std::end(words), [word](const char* w) { return word == w; });
    });
  }
  return found;
}

// A link from a note back to the text.
inline bool isBacklink(const char* const* atts) {
  static constexpr const char* WORDS[] = {"backlink", "referrer", "doc-backlink"};
  return hasSemantic(atts, WORDS);
}

// Whether text has more than the spaces, brackets, commas and arrows that can stand around a link back.
inline bool printsText(std::string_view text) {
  static constexpr std::string_view IGNORED[] = {" ",  "\t", "\n", "\r", "\xC2\xA0", "　", "[",  "(",
                                                 "［", "〔", "（", "【", "]",        ")",  "］", "〕",
                                                 "）", "】", ",",  "，", "、",       "^",  "↑"};
  while (!text.empty()) {
    const auto* const it = std::find_if(std::begin(IGNORED), std::end(IGNORED), [text](const std::string_view ignored) {
      return text.substr(0, ignored.size()) == ignored;
    });
    if (it == std::end(IGNORED)) return true;
    text.remove_prefix(it->size());
  }
  return false;
}

// Whether a link label is a note mark that no other link uses: "*", "†2", "※1", "注3", "（注3）", "¹", or a number of
// up to three digits in square brackets. Round brackets need a symbol: "（1）" also numbers sections. `squareBracket`
// says that a "[" was cut from its start.
inline bool isNoteMark(std::string_view label, const bool squareBracket) {
  const auto cut = [&label](const auto& marks) {
    const auto* const mark = std::find_if(std::begin(marks), std::end(marks), [&label](const std::string_view m) {
      return label.substr(0, m.size()) == m;
    });
    if (mark == std::end(marks)) return false;
    label.remove_prefix(mark->size());
    return true;
  };
  static constexpr std::string_view SQUARE[] = {"［", "〔"};
  static constexpr std::string_view ROUND[] = {"(", "（", "【"};
  static constexpr std::string_view SYMBOLS[] = {"*",  "＊", "†",    "‡",    "※",    "注",
                                                 "註", "주", "訳注", "原注", "脚注", "각주"};
  static constexpr std::string_view RAISED[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};
  static constexpr std::string_view DIGITS[] = {"0",  "1",  "2",  "3",  "4",  "5",  "6",  "7",  "8",  "9",  "〇",
                                                "０", "１", "２", "３", "４", "５", "６", "７", "８", "９", "一",
                                                "二", "三", "四", "五", "六", "七", "八", "九", "十"};
  static constexpr std::string_view CLOSING[] = {"]", "］", "〕", ")", "）", "】"};
  constexpr int MAX_DIGITS = 3;
  if (cut(RAISED)) {
    while (cut(RAISED)) {
    }
    return label.empty();
  }
  const bool square = cut(SQUARE) || squareBracket;
  if (!square) cut(ROUND);
  bool symbol = false;
  while (cut(SYMBOLS)) symbol = true;
  int digits = 0;
  while (cut(DIGITS)) ++digits;
  cut(CLOSING);
  return label.empty() && (symbol || (square && digits > 0 && digits <= MAX_DIGITS));
}

// Tells a reference to a footnote from other links while the link is parsed. The book's own marking decides. Without
// one, a superscript or a note mark counts, but not at the start of a line: there it is the way back from a note.
class NoteLink {
 public:
  void open(const char* const* atts, const bool startsLine) {
    static constexpr const char* WORDS[] = {"noteref", "doc-noteref"};
    marked = hasSemantic(atts, WORDS);
    backlink = !marked && isBacklink(atts);
    atLineStart = startsLine;
    raised = squareBracket = hasText = false;
  }
  void addText(const char* text, const int len, const bool superscript) {
    for (int i = 0; i < len; ++i) {
      if (parser_rules::isHtmlSpace(text[i])) continue;
      if (!hasText) squareBracket = text[i] == '[';
      hasText = true;
      raised = raised || superscript;
      return;
    }
  }
  // `label` after trimLabel().
  bool isNote(const std::string_view href, const std::string_view label) const {
    return marked || (!backlink && !atLineStart && looksLikeNote(href, label));
  }
  // Whether this is a way back at the start of a line. A link after it can be one too: "a b Text of the note".
  bool isWayBack(const std::string_view href, const std::string_view label) const {
    return !marked && atLineStart && (backlink || looksLikeNote(href, label));
  }

 private:
  bool looksLikeNote(const std::string_view href, const std::string_view label) const {
    constexpr size_t MAX_RAISED_LABEL = 12;  // bytes
    if (label.empty() || href.find('#') == std::string_view::npos) return false;
    return (raised && label.size() <= MAX_RAISED_LABEL) || isNoteMark(label, squareBracket);
  }

  bool marked = false;
  bool backlink = false;
  bool atLineStart = false;
  bool raised = false;
  bool squareBracket = false;
  bool hasText = false;
};

}  // namespace epub_link
