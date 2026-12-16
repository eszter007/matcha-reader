#pragma once

#include <Epub/ParagraphIndent.h>

#include <cstdint>

constexpr uint8_t migrateParagraphIndentSpaces(const bool hasSavedWidth, const int savedWidth,
                                               const bool extraParagraphSpacing) {
  (void)extraParagraphSpacing;
  if (!hasSavedWidth) return paragraph_indent::BOOK;
  if (savedWidth < 0) return 0;
  if (savedWidth == paragraph_indent::BOOK) return paragraph_indent::BOOK;
  return savedWidth > paragraph_indent::MAX_SPACES ? paragraph_indent::MAX_SPACES : static_cast<uint8_t>(savedWidth);
}
