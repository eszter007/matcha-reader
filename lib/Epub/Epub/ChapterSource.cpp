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

Styles loadStyles(ChapterHtml& html, const char* module, const Epub& epub, const std::string& path,
                  const ReaderRenderSpec& spec, const bool verticalText, GfxRenderer& renderer) {
  CssParser* const css = epub.getCssParser();
  // Publisher fonts need the rules too: font-family says which text each one draws.
  if (!css || (!spec.embeddedStyle && spec.bookFontsSignature == 0)) return {};
  // The font caches usually hold the largest blocks. They load again when text is drawn.
  if (ESP.getMaxAllocHeap() < 64 * 1024) {
    if (auto* fonts = renderer.getFontCacheManager()) {
      LOG_INF(module, "Low heap before CSS load (maxAlloc=%u); releasing font memory", ESP.getMaxAllocHeap());
      fonts->releaseAllFontMemory();
    }
  }
  css->setVerticalText(verticalText);
  // Only the stylesheets the chapter links: rules from a stylesheet meant for other pages (an image page's centred
  // body) must not apply here.
  switch (chapter_css::load(*css, html.path(), epub.stylesheetFilterFor(html.path(), path))) {
    case chapter_css::Result::Loaded:
      break;
    case chapter_css::Result::LowMemory:
      LOG_ERR(module, "CSS rules do not fit (maxAlloc=%u, free=%u)", ESP.getMaxAllocHeap(), ESP.getFreeHeap());
      return {Styles::Result::LowMemory};
    case chapter_css::Result::HtmlUnreadable:
      html.readFailed();
      [[fallthrough]];
    case chapter_css::Result::Retry:
      LOG_ERR(module, "CSS not read from the card");
      return {Styles::Result::Retry};
  }
  LOG_DBG(module, "%u CSS rules for the chapter; maxAlloc=%u free=%u", static_cast<unsigned>(css->ruleCount()),
          ESP.getMaxAllocHeap(), ESP.getFreeHeap());
  return {Styles::Result::Ready, css};
}

}  // namespace chapter_source
