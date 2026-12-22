#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "css/CssParser.h"

// The CSS rules for the horizontal layout of one chapter.
namespace chapter_css {

// The heap that the rules of a chapter with many classes must leave. The parser grows its word lists with plain new,
// which restarts the device when it fails: a parse has failed at 34.7 KB free with a largest block of 11 KB. Above
// that, since the fonts can have been released just before and load again during the build.
inline constexpr size_t MIN_FREE_HEAP = 48 * 1024;
inline constexpr size_t MIN_LARGEST_BLOCK = 24 * 1024;

// The class names whose rules are loaded when all of them leave too little heap: the first ones in the chapter.
inline constexpr size_t FEW_CLASSES = 64;

// Anything but Loaded: the chapter must not be built now, since it would be saved without its styles.
enum class Result : uint8_t {
  Loaded,          // also for a book that has no CSS cache
  Retry,           // a card error in the CSS cache, or too little memory
  HtmlUnreadable,  // a card error in the chapter's HTML
};

// Loads into `css` the rules that the chapter at `htmlPath` can use: those of the book's stylesheets it links, then its
// own <style> blocks.
Result load(CssParser& css, const std::string& htmlPath, const CssParser::StylesheetFilter& stylesheets);

}  // namespace chapter_css
