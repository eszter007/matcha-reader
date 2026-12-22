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

// Largest block for a session without TLS: what the driver itself needs.
inline constexpr uint32_t LARGEST_BLOCK_WITHOUT_TLS = 12 * 1024;

// Frees font memory and checks the heap. False when there is too little: the fonts are loaded
// again, and the screen shows its own message. beforeReload runs just before that, for what the
// fonts depend on (the interface language).
bool makeRoom(GfxRenderer& renderer, const char* tag, HeapFloor floor = {}, Release release = Release::AllFonts,
              void (*beforeReload)() = nullptr);

// Unloads the SD fonts and glyph caches, and remembers the CJK companion the UI had asked for. For a
// screen that is about to allocate for its session; makeRoom() does it for the others.
void releaseFonts(GfxRenderer& renderer);

// makeRoom(), then the Wi-Fi screen for startActivityForResult(). Null when refused or out of
// memory, with the fonts loaded again.
std::unique_ptr<WifiSelectionActivity> makeScreen(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                  const char* tag, HeapFloor floor = {},
                                                  Release release = Release::AllFonts);

// Loads the reader's fonts and the UI font again, with the CJK companion the list underneath had
// asked for. Call it at the end of onExit(), after the screen's silent restart: a board that ends
// Wi-Fi in place returns from that call, and nothing else brings the fonts back. Does nothing while
// Wi-Fi is on: a server that is still running needs the heap.
void reloadFonts(GfxRenderer& renderer);

}  // namespace wifistart
