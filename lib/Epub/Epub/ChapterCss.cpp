#include "ChapterCss.h"

#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>

#include "HtmlClassScan.h"

namespace chapter_css {
namespace {

Result failure(CssParser& css) {
  css.releasePools();
  return css.loadRanOutOfMemory() ? Result::LowMemory : Result::Retry;
}

}  // namespace

bool heapLow() {
  const auto heap = HalMemory::getDefaultHeap();
  return heap.freeBytes < MIN_FREE_HEAP || heap.largestBlockBytes < MIN_LARGEST_BLOCK;
}

Result save(CssParser& css, const int spineIndex, const std::string& htmlPath,
            const CssParser::StylesheetFilter& stylesheets) {
  // Heap, not stack: 512 bytes.
  const auto classes = makeUniqueNoThrow<CssClassFilter>();
  if (!classes) {
    LOG_ERR("CSS", "OOM: class list");
    return Result::LowMemory;
  }
  if (!collectHtmlClasses(htmlPath, *classes)) return Result::HtmlUnreadable;
  if (!css.saveChapterRules(css.chapterRulesPath(spineIndex), htmlPath, *classes, stylesheets)) return failure(css);
  return Result::Loaded;
}

Result load(CssParser& css, const int spineIndex, const std::string& htmlPath, const bool verticalText) {
  const std::string file = css.chapterRulesPath(spineIndex);
  CssParser::RuleChoice choice;
  choice.verticalText = verticalText;
  choice.stopWhen = &heapLow;
  css.releasePools();
  const bool loaded = css.loadFromCache(choice, file);
  if (loaded && (css.empty() || !heapLow())) return Result::Loaded;
  if (!loaded && !css.loadRanOutOfMemory()) return failure(css);

  css.releasePools();
  const auto classes = makeUniqueNoThrow<CssClassFilter>();
  if (!classes) return Result::LowMemory;
  const auto names = collectHtmlClasses(htmlPath, *classes, FEW_CLASSES);
  if (!names) return Result::HtmlUnreadable;
  LOG_ERR("CSS", "Not all rules fit; loading those of the first %u classes", static_cast<unsigned>(*names));
  // As much as the heap takes: with this few classes there is nothing smaller to try.
  choice.classes = classes.get();
  choice.stopWhen = nullptr;
  if (!css.loadFromCache(choice, file)) return failure(css);
  return *names < FEW_CLASSES ? Result::Loaded : Result::LoadedInPart;
}

}  // namespace chapter_css
