#pragma once

#include <cstdint>
#include <string_view>

class VerticalSection;

// Finds saved text (a highlight's or a bookmark's) in a vertical chapter, near the offset it was saved at.
namespace verticalTextSearch {

struct Range {
  uint32_t start = 0;
  uint32_t end = 0;
};

enum class Found : uint8_t {
  Yes,         // out holds where the text is
  No,          // not near `saved`, or two places are equally near
  Unreadable,  // a page could not be read; try again later
};

// Where `text` is in the chapter, nearest to the offset `saved`. Spaces are not compared.
Found find(const VerticalSection& section, std::string_view text, uint32_t saved, Range& out);

// Corrects the saved range of `text`: moved to where the text is, and it ends where the text does. The saved end stays
// when it is later and the range starts right, or the text was cut at its length limit (`textCut`). Unchanged unless
// the result is Yes.
Found correctRange(const VerticalSection& section, std::string_view text, bool textCut, Range& saved);

// How far from its saved offset a text is looked for, in codepoints.
constexpr uint32_t SEARCH_CODEPOINTS = 2048;

}  // namespace verticalTextSearch
