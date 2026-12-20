#pragma once

#include <string>

struct VerticalPage;
class Page;

namespace PageTextExtractor {

// Extract plain UTF-8 text from a vertical page's glyph stream.
// Inserts newlines at paragraph boundaries. Skips rotated-run duplicate glyphs.
// fontStyle >= 0 takes the glyphs of one style, for a font prewarm. List markers are not text: only a
// prewarm, or a caller that sets listMarkers, gets them.
std::string fromVerticalPage(const VerticalPage& page, int fontStyle = -1, bool listMarkers = false);

// Extract plain UTF-8 text from a horizontal page's element tree.
std::string fromHorizontalPage(const Page& page);

}  // namespace PageTextExtractor
