#include "ChapterSource.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <InflateStream.h>
#include <Logging.h>

#include <optional>

#include "ChapterCss.h"
#include "ChapterHtml.h"
#include "Epub.h"

namespace chapter_source {
namespace {

// The largest block that making a chapter's rule file asks for is 4 KB.
constexpr uint32_t SAVE_RULES_BLOCK = 8 * 1024;

struct UnpackRequest {
  const Epub& epub;
  const std::string& path;
  GfxRenderer& renderer;
};

bool unpack(const void* ctx, HalFile& out) {
  const auto& request = *static_cast<const UnpackRequest*>(ctx);
  // The page stays on the panel during the loan, which marks the buffer stale.
  std::optional<GfxRenderer::FrameBufferLoan> loan;
  if ((HalMemory::largestBlockFor(INFLATE_HEAP_NEEDED) < INFLATE_HEAP_NEEDED ||
       HalMemory::largestBlockFor(InflateStream::stateBytes()) < InflateStream::stateBytes()) &&
      request.renderer.hasFrameBuffer()) {
    loan.emplace(request.renderer);
  }
  // Two buffers of this size come from the heap also with the loan. Larger ones mean fewer card writes.
  const uint32_t largest = ESP.getMaxAllocHeap();
  const auto fits = [largest](const size_t chunk) { return largest >= 2 * chunk + 4 * 1024; };
  size_t chunk = 4 * 1024;
  if (fits(16 * 1024) && (loan || largest >= 96 * 1024)) {
    chunk = 16 * 1024;
  } else if (fits(8 * 1024)) {
    chunk = 8 * 1024;
  }
  return request.epub.readItemContentsToStream(request.path, out, chunk);
}

}  // namespace

bool openHtml(ChapterHtml& html, const char* module, const Epub& epub, const int spineIndex, GfxRenderer& renderer) {
  const std::string path = epub.getSpineItem(spineIndex).href;
  const UnpackRequest request{epub, path, renderer};
  return html.open(module, epub.getCachePath(), spineIndex, &unpack, &request);
}

std::string folderOf(const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

void FreeRules::operator()(CssParser* const rules) const { rules->releasePools(); }

Styles loadStyles(ChapterHtml& html, const char* module, const Epub& epub, const int spineIndex,
                  const ReaderRenderSpec& spec, const bool verticalText, GfxRenderer& renderer) {
  using chapter_css::Result;
  CssParser* const css = epub.getCssParser();
  // Publisher fonts need the rules too: font-family says which text each one draws.
  if (!css || (!spec.embeddedStyle && spec.bookFontsSignature == 0)) return {};

  const auto load = [&] {
    Result result = chapter_css::load(*css, spineIndex, html.path(), verticalText);
    if (result != Result::Retry) return result;
    // The first layout of this chapter, or its rule file is damaged.
    if (ESP.getMaxAllocHeap() < SAVE_RULES_BLOCK) return Result::LowMemory;
    // Only the stylesheets the chapter links: rules from a stylesheet meant for other pages (an image page's centred
    // body) must not apply here.
    const auto stylesheets = epub.stylesheetFilterFor(html.path(), epub.getSpineItem(spineIndex).href);
    if (!stylesheets) return Result::Retry;
    result = chapter_css::save(*css, spineIndex, html.path(), *stylesheets);
    return result == Result::Loaded ? chapter_css::load(*css, spineIndex, html.path(), verticalText) : result;
  };
  // The font caches usually hold the largest blocks. They load again when text is drawn.
  const auto releaseFonts = [&] {
    auto* fonts = renderer.getFontCacheManager();
    if (!fonts) return false;
    LOG_INF(module, "Low heap for the CSS (maxAlloc=%u); releasing font memory", ESP.getMaxAllocHeap());
    fonts->releaseAllFontMemory();
    return true;
  };
  const bool released = ESP.getMaxAllocHeap() < 64 * 1024 && releaseFonts();
  Result result = load();
  if ((result == Result::LowMemory || result == Result::LoadedInPart) && !released) {
    css->releasePools();
    if (releaseFonts()) result = load();
  }
  if (result == Result::HtmlUnreadable) html.readFailed();
  if (result != Result::Loaded && result != Result::LoadedInPart) {
    LOG_ERR(module, "No CSS rules: %s (maxAlloc=%u, free=%u)", result == Result::LowMemory ? "low heap" : "card error",
            ESP.getMaxAllocHeap(), ESP.getFreeHeap());
    return {result, nullptr};
  }
  LOG_DBG(module, "%u CSS rules for the chapter; maxAlloc=%u free=%u", static_cast<unsigned>(css->ruleCount()),
          ESP.getMaxAllocHeap(), ESP.getFreeHeap());
  return {result, ChapterRules(css)};
}

}  // namespace chapter_source
