#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "ChapterCss.h"
#include "ReaderRenderSpec.h"

class ChapterHtml;
class Epub;
class GfxRenderer;

// What a chapter is laid out from, in either reading direction: its HTML on the card and the book's CSS rules for it.
namespace chapter_source {

// Below this largest block the chapter is unpacked in the lent framebuffer, which leaves the framebuffer white
// afterwards. The heap must hold a 32 KB window, about 8 KB of state and two 8 KB buffers.
inline constexpr uint32_t INFLATE_HEAP_NEEDED = 64 * 1024;

// Opens the chapter's HTML, unpacked from the book first when the card does not have it. `module` tags the log lines.
bool openHtml(ChapterHtml& html, const char* module, const Epub& epub, int spineIndex, GfxRenderer& renderer);

// The folder of a file in the book, with a slash at the end; empty at the top.
std::string folderOf(const std::string& path);

// The book's one rule table, filled for a chapter. The rules are freed with this pointer; the table stays with the
// book.
struct FreeRules {
  void operator()(CssParser* rules) const;
};
using ChapterRules = std::unique_ptr<CssParser, FreeRules>;

struct Styles {
  chapter_css::Result result = chapter_css::Result::Loaded;
  ChapterRules rules;  // can be null when Loaded: no setting asks for the CSS, or the book has none
};
// Loads the rules that the chapter can use, for one text direction. Gives up font memory on a low heap.
Styles loadStyles(ChapterHtml& html, const char* module, const Epub& epub, int spineIndex, const ReaderRenderSpec& spec,
                  bool verticalText, GfxRenderer& renderer);

}  // namespace chapter_source
