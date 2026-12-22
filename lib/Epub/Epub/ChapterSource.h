#pragma once

#include <cstdint>
#include <string>

#include "ReaderRenderSpec.h"

class ChapterHtml;
class CssParser;
class Epub;
class GfxRenderer;

// What a chapter is laid out from, in either reading direction: its HTML on the card and the book's CSS rules for it.
namespace chapter_source {

// Below this largest block the chapter is unpacked in the lent framebuffer (32 KB window plus about 11 KB of state),
// which leaves the framebuffer white afterwards.
inline constexpr uint32_t INFLATE_HEAP_NEEDED = 48 * 1024;

// Opens the chapter's HTML, unpacked from the book first when the card does not have it. `module` tags the log lines.
bool openHtml(ChapterHtml& html, const char* module, const Epub& epub, int spineIndex, GfxRenderer& renderer);

// The folder of a file in the book, with a slash at the end; empty at the top.
std::string folderOf(const std::string& path);

struct Styles {
  enum class Result : uint8_t {
    Ready,      // `rules` can still be null: no setting asks for the CSS, or the book has none
    Retry,      // a card error: a chapter built now would be saved without its styles
    LowMemory,  // `rules` is null
  } result = Result::Ready;
  // The book's one rule table, filled for this chapter. Call releasePools() when the chapter is parsed.
  CssParser* rules = nullptr;
};
// Loads the rules that the chapter can use, for one text direction. Gives up font memory first on a low heap.
// `path` is the chapter's file in the book.
Styles loadStyles(ChapterHtml& html, const char* module, const Epub& epub, const std::string& path,
                  const ReaderRenderSpec& spec, bool verticalText, GfxRenderer& renderer);

}  // namespace chapter_source
