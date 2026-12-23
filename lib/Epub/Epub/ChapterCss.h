#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "css/CssParser.h"

// The CSS rules for the layout of one chapter.
namespace chapter_css {

// The heap that the rules of a chapter with many classes must leave. The parser grows its word lists with plain new,
// which restarts the device when it fails: a parse has failed at 34.7 KB free with a largest block of 11 KB. Above
// that, since the fonts can have been released just before and load again during the build.
inline constexpr size_t MIN_FREE_HEAP = 48 * 1024;
inline constexpr size_t MIN_LARGEST_BLOCK = 24 * 1024;

// Whether less than that is free.
bool heapLow();

// The class names whose rules are loaded when all of them leave too little heap: the first ones in the chapter.
inline constexpr size_t FEW_CLASSES = 64;

enum class Result : uint8_t {
  Loaded,        // also for a book that has no CSS cache
  LoadedInPart,  // low heap: only the rules for the first FEW_CLASSES classes
  // No rules are held after these. A chapter built now would be saved without its styles.
  Retry,  // a card error
  LowMemory,
  HtmlUnreadable,  // a card error in the chapter's HTML
};

// Saves the rules that the chapter can use to its rule file: those of the book's stylesheets it links, then its own
// <style> blocks. They do not depend on the settings, so this is done once for a chapter. Loaded when it is done.
Result save(CssParser& css, int spineIndex, const std::string& htmlPath,
            const CssParser::StylesheetFilter& stylesheets);

// Loads the chapter's rule file for one text direction. Retry when it is missing or damaged: save() writes it again.
Result load(CssParser& css, int spineIndex, const std::string& htmlPath, bool verticalText);

}  // namespace chapter_css
