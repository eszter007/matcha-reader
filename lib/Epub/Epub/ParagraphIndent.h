#pragma once

#include <cstdint>

// Paragraph Indentation values. 0-5 are a fixed indent in spaces for every paragraph.
namespace paragraph_indent {
inline constexpr uint8_t MAX_SPACES = 5;
// The book's own text-indent; a paragraph the book gives none is not indented.
inline constexpr uint8_t BOOK = 6;
// Layout only: BOOK when paragraphs have no extra spacing, so a book without text-indent still
// shows where paragraphs start.
inline constexpr uint8_t BOOK_OR_SPACES = 7;
inline constexpr uint8_t BOOK_FALLBACK_SPACES = 2;
}  // namespace paragraph_indent
