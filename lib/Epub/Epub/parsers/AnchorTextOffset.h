#pragma once

#include <cstdint>
#include <optional>
#include <string>

// Text offset (ChapterHtmlReader) of the first non-whitespace character at or after the element with this id.
// nullopt when the id or text after it is missing. Text that only the book's CSS hides is counted here, so in such
// a chapter the offset can be too large by the length of that text.
std::optional<uint32_t> findAnchorTextOffset(const std::string& htmlPath, const std::string& anchor);
