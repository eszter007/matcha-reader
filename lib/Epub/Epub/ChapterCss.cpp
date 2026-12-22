#include "ChapterCss.h"

#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>

#include "HtmlClassScan.h"

namespace chapter_css {
namespace {

bool heapLow() {
  const auto heap = HalMemory::getDefaultHeap();
  return heap.freeBytes < MIN_FREE_HEAP || heap.largestBlockBytes < MIN_LARGEST_BLOCK;
}

Result loadRules(CssParser& css, const std::string& htmlPath, const CssClassFilter* classes,
                 const CssParser::StylesheetFilter& stylesheets, bool (*stopWhen)()) {
  if (!css.loadFromCache(classes, &stylesheets, stopWhen)) {
    if (css.loadCanRetry()) return css.loadRanOutOfMemory() ? Result::LowMemory : Result::Retry;
    LOG_DBG("CSS", "No CSS cache; only the chapter's own rules apply");
  }
  css.loadStyleBlocks(htmlPath);
  if (css.loadCanRetry()) return Result::HtmlUnreadable;
  return stopWhen && stopWhen() ? Result::LowMemory : Result::Loaded;
}

}  // namespace

Result load(CssParser& css, const std::string& htmlPath, const CssParser::StylesheetFilter& stylesheets) {
  // Heap, not stack: 512 bytes, freed once the rules are loaded.
  auto classes = makeUniqueNoThrow<CssClassFilter>();
  const auto names = classes ? collectHtmlClasses(htmlPath, *classes) : std::nullopt;
  if (!names) {
    LOG_ERR("CSS", "No class list for this chapter; loading the CSS unfiltered");
    classes.reset();
  }
  const bool many = names && *names > FEW_CLASSES;
  Result result = loadRules(css, htmlPath, classes.get(), stylesheets, many ? &heapLow : nullptr);
  if (many && result == Result::LowMemory) {
    LOG_ERR("CSS", "Rules of %u classes do not fit; loading those of the first %u", static_cast<unsigned>(*names),
            static_cast<unsigned>(FEW_CLASSES));
    css.releasePools();
    *classes = CssClassFilter();
    // As much as the heap takes: with this few classes there is nothing smaller to try.
    if (collectHtmlClasses(htmlPath, *classes, FEW_CLASSES)) {
      result = loadRules(css, htmlPath, classes.get(), stylesheets, nullptr);
    }
  }
  if (result != Result::Loaded) css.releasePools();
  return result;
}

}  // namespace chapter_css
