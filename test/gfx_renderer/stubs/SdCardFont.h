#pragma once

// An SD font as the renderer sees it: `glyphs` is on the card, `table` in RAM once a build asked for it.

#include <EpdFont.h>
#include <Utf8.h>

#include <cstddef>
#include <cstdint>
#include <map>

class SdCardFont {
 public:
  std::map<uint32_t, uint16_t> glyphs;  // advance (12.4) of each covered codepoint
  std::map<uint32_t, uint16_t> table;

  static SdCardFont* fromMissCtx(void* ctx) { return static_cast<SdCardFont*>(ctx); }
  uint8_t resolveStyle(uint8_t style) const { return style; }
  bool coversCodepoint(uint32_t cp, uint8_t = 0) const { return glyphs.count(cp) != 0; }
  bool hasAdvanceTable() const { return !table.empty(); }
  uint16_t getAdvance(uint32_t cp, uint8_t) const {
    const auto it = table.find(cp);
    return it == table.end() ? 0 : it->second;
  }
  const EpdFont* getEpdFont(uint8_t) const { return nullptr; }
  bool isOverflowGlyph(const EpdGlyph*) const { return false; }
  const uint8_t* getOverflowBitmap(const EpdGlyph*) const { return nullptr; }
  int buildAdvanceTablePacked(const char* const* segments, const size_t*, size_t count, bool, bool, uint8_t,
                              const char*) {
    int missed = 0;
    for (size_t i = 0; i < count; i++) {
      auto text = reinterpret_cast<const uint8_t*>(segments[i]);
      while (const uint32_t cp = utf8NextCodepoint(&text)) {
        const auto it = glyphs.find(cp);
        if (it == glyphs.end()) {
          missed++;
        } else {
          table.insert(*it);
        }
      }
    }
    return missed;
  }
  template <typename... Args>
  int prewarm(Args...) {
    return 0;
  }
  void clearCache() {}
};
