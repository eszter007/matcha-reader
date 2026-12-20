#pragma once

#include <Utf8.h>

#include <cstring>

#include "FootnoteEntry.h"

// What counts as a link inside the book, and the label it gets in the Links and footnotes list.
// Shared by the horizontal and the vertical chapter parser.
namespace epub_link {

inline bool isInternal(const char* href) {
  if (!href || href[0] == '\0') return false;
  static constexpr const char* EXTERNAL_SCHEMES[] = {"http://", "https://", "mailto:", "ftp://", "tel:", "javascript:"};
  for (const char* scheme : EXTERNAL_SCHEMES) {
    if (strncmp(href, scheme, strlen(scheme)) == 0) return false;
  }
  return true;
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

}  // namespace epub_link
