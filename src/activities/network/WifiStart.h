#pragma once

#include <cstdint>
#include <memory>

#include "WifiSelectionActivity.h"
#include "network/HttpDownloader.h"

// What every screen does before Wi-Fi starts and after it ended. Where a screen goes from there
// (which parent, which restart) stays with the screen.
namespace wifistart {

// Free heap and largest block needed before the radio starts. Wi-Fi start-up claims tens of KB and
// cannot fail gracefully once the heap is gone, so refuse while that is still possible.
struct HeapFloor {
  uint32_t freeBytes = HttpDownloader::MIN_TLS_FREE_HEAP;
  uint32_t largestBlock = HttpDownloader::MIN_TLS_MAX_ALLOC;
};

enum class Release : uint8_t {
  AllFonts,     // resident SD fonts and glyph caches: a TLS handshake needs a ~20 KB block
  GlyphCaches,  // keeps the fonts of the book underneath; for a session without TLS
};

// Frees font memory and checks the heap. False when there is too little: the fonts are loaded
// again, and the screen shows its own message.
bool makeRoom(GfxRenderer& renderer, const char* tag, HeapFloor floor = {}, Release release = Release::AllFonts);

// makeRoom(), then the Wi-Fi screen for startActivityForResult(). Null when refused or out of
// memory, with the fonts loaded again.
std::unique_ptr<WifiSelectionActivity> makeScreen(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                  const char* tag, HeapFloor floor = {},
                                                  Release release = Release::AllFonts);

// Call at the end of onExit(), after the screen's silent restart. A board that ends Wi-Fi in place
// returns from that call, and nothing else brings back the fonts for the screen underneath.
void reloadFonts(GfxRenderer& renderer);

}  // namespace wifistart
