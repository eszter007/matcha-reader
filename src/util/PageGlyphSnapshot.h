#pragma once

#include <cstdint>
#include <string>
#include <vector>

class TtfEpdFont;

// The glyphs of the page a book was closed on, saved in the book's cache so the
// first page after reopening draws from them instead of rasterizing each one.
namespace PageGlyphSnapshot {

struct Glyph {
  int fontId;
  uint8_t style;
  uint32_t codepoint;
};

// The vector font registered under fontId, or nullptr.
using FontLookup = TtfEpdFont* (*)(void* ctx, int fontId);

// Saves the cached bitmaps of glyphs (sorted and deduplicated in place); glyphs of fonts
// the lookup does not know, or not cached, are left out.
void save(const std::string& cachePath, std::vector<Glyph>& glyphs, FontLookup lookup, void* ctx);

// Loads a snapshot into the glyph caches of the fonts it was saved for. Returns the glyph count.
int restore(const std::string& cachePath, FontLookup lookup, void* ctx);

}  // namespace PageGlyphSnapshot
