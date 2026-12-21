#pragma once

#include <cstdint>
#include <string>

struct VerticalPage;
class Page;

namespace PageTextExtractor {

// Extract plain UTF-8 text from a vertical page's glyph stream.
// Inserts newlines at paragraph boundaries. Skips rotated-run duplicate glyphs.
// fontStyle >= 0 takes the glyphs of one style, for a font prewarm. List markers are not text: only a
// prewarm, or a caller that sets listMarkers, gets them.
std::string fromVerticalPage(const VerticalPage& page, int fontStyle = -1, bool listMarkers = false);

// Calls `visit` with each character a vertical page draws in the body font, and the style it is drawn in:
// the text, list numbers in the regular style, and with `furigana` the readings in the glyph's style and the
// regular one. Bullets are drawn as shapes and images are not text, so neither is visited.
void forEachVerticalPageCharacter(const VerticalPage& page, bool furigana,
                                  void (*visit)(void* ctx, uint8_t style, uint32_t codepoint), void* ctx);

// Extract plain UTF-8 text from a horizontal page's element tree.
std::string fromHorizontalPage(const Page& page);

}  // namespace PageTextExtractor
