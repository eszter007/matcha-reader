#pragma once

#include <freertos/FreeRTOS.h>

#include <cstdint>
#include <optional>

class GfxRenderer;
class Page;
struct VerticalPage;

// Whether a tap is on text. record() keeps a horizontal page's text lines as the render task drew
// them, so the main loop can ask without the render lock, which the render task holds for the whole
// e-ink refresh. The lines (64 x 8 bytes) live in the object; a page with more is asked with textAt().
class PageTapText {
 public:
  // Render task only.
  void record(const GfxRenderer& renderer, const Page& page, int fontId, int marginTop, int marginLeft, bool hideRuby);
  // Any task. nullopt when no lines are recorded for the page: it is being drawn or has too many.
  // reach: how far around text still counts, in half lines.
  std::optional<bool> hit(int x, int y, int reach) const;

 private:
  struct Line {
    int16_t left, top, right, bottom;
  };
  static constexpr uint8_t MAX_LINES = 64;
  Line lines[MAX_LINES] = {};
  uint8_t lineCount = 0;
  bool valid = false;  // under mux; lines are only written while it is false
  int16_t slop = 0;
  mutable portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
};

// The same question asked of a loaded page. The caller holds the render lock for a vertical page.
// Vertical text counts from the character itself at reach 1, and half a cell more per further step.
bool textAt(const GfxRenderer& renderer, const Page& page, int fontId, int marginTop, int marginLeft, bool hideRuby,
            int x, int y, int reach);
bool textAt(const GfxRenderer& renderer, const VerticalPage& page, int fontId, int marginTop, int marginLeft, int x,
            int y, int reach);
