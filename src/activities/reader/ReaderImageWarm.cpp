#include "ReaderImageWarm.h"

#include <Arduino.h>
#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/ReaderRenderSpec.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <string>

#include "RenderYield.h"

namespace {
// Largest-contiguous-block floor for the background image warm. The warm needs the same
// working set the page-turn decode it replaces would need (JPEG decoder ~20KB contiguous +
// pixel-cache band <= 24KB); below this the decode would fail either way, so don't try --
// the page-turn path keeps its existing on-demand behavior.
constexpr uint32_t MIN_ALLOC = 30 * 1024;
// Floor when the decoder itself can sit in the lent framebuffer: what remains on the heap is the
// PNG row buffer, the gray line buffer and the cache stream.
constexpr uint32_t LOAN_MIN_ALLOC = 12 * 1024;
// The page's framebuffer bytes, parked here while a decode borrows the framebuffer.
constexpr char FRAMEBUFFER_STASH_PATH[] = "/.crosspoint/fbstash.bin";
}  // namespace

bool ReaderImageWarm::heapOk() const {
  const uint32_t largest = ESP.getMaxAllocHeap();
  return largest >= MIN_ALLOC || (largest >= LOAN_MIN_ALLOC && renderer.hasFrameBuffer());
}

ImageBlock::WarmResult ReaderImageWarm::warmInFramebuffer(const ImageBlock& block, const Pass& pass) {
  // The panel keeps showing the page while its framebuffer is lent, but menus and popups drawn
  // over it later read those bytes, so they wait on SD and come back after the decode.
  const bool pageInBuffer = !renderer.frameBufferContentsStale();
  uint8_t* frame = renderer.getFrameBuffer();
  const size_t frameSize = renderer.getBufferSize();
  if (!frame) return ImageBlock::WarmResult::Failed;  // already lent: the loan below would be inert
  {
    HalFile stash;
    if (!Storage.openFileForWrite("IWARM", FRAMEBUFFER_STASH_PATH, stash) ||
        stash.write(frame, frameSize) != frameSize) {
      LOG_ERR("IWARM", "Could not stash the framebuffer; skipping %s", block.getImagePath().c_str());
      return ImageBlock::WarmResult::Failed;
    }
  }

  ImageBlock::WarmResult result;
  {
    GfxRenderer::FrameBufferLoan loan(renderer);
    result = block.warmCache(renderer, &RenderYield::shouldStop, &pass.yield, /*decoderInLentFramebuffer=*/true);
  }

  frame = renderer.getFrameBuffer();
  HalFile stash;
  if (frame && Storage.openFileForRead("IWARM", FRAMEBUFFER_STASH_PATH, stash) &&
      stash.read(frame, frameSize) == static_cast<int>(frameSize)) {
    if (pageInBuffer) renderer.markFrameBufferContentsRestored();
  } else {
    LOG_ERR("IWARM", "Could not restore the stashed framebuffer; redrawing the page");
    pass.job.redraw();
  }
  return result;
}

void ReaderImageWarm::redrawAfterDeferredDecode(const int page, const Pass& pass) {
  if (pass.warmedCount == 0) return;
  const RedrawKey key{pass.job.spine, page, pass.job.vertical};
  if (key == lastRedraw) return;
  lastRedraw = key;
  pass.job.redraw();
}

bool ReaderImageWarm::warmImage(const ImageBlock& block, Pass& pass) {
  if (block.getImagePath() == failedPath) {
    return true;
  }
  const bool needsLoan = block.needsFramebufferLoanToDecode();
  // The lower LOAN_MIN_ALLOC floor only covers a decoder parked in the framebuffer.
  if (!needsLoan && ESP.getMaxAllocHeap() < MIN_ALLOC) {
    pass.skippedForHeap = true;
    return true;
  }
  const auto res =
      needsLoan ? warmInFramebuffer(block, pass) : block.warmCache(renderer, &RenderYield::shouldStop, &pass.yield);
  if (res == ImageBlock::WarmResult::Failed) {
    failedPath = block.getImagePath();
  } else if (res == ImageBlock::WarmResult::Warmed) {
    pass.warmedCount++;
  }
  return res != ImageBlock::WarmResult::Cancelled;
}

bool ReaderImageWarm::warmPageImages(const VerticalPage& page, Pass& pass) {
  if (!page.isImagePage()) {
    // Inline images ride in the text as glyphs whose text is "path\tsrc\twidth\theight".
    for (const auto& g : page.glyphs) {
      if (!VerticalParsedText::isImageMarker(g.codepoint)) continue;
      const std::string& info = page.glyphTextStr(g);
      const size_t t1 = info.find('\t');
      const size_t t2 = t1 == std::string::npos ? t1 : info.find('\t', t1 + 1);
      const size_t t3 = t2 == std::string::npos ? t2 : info.find('\t', t2 + 1);
      if (t3 == std::string::npos) continue;
      const int w = atoi(info.c_str() + t2 + 1);
      const int h = atoi(info.c_str() + t3 + 1);
      if (w <= 0 || h <= 0) continue;
      if (!warmImage(ImageBlock(info.substr(0, t1), info.substr(t1 + 1, t2 - t1 - 1), static_cast<int16_t>(w),
                                static_cast<int16_t>(h)),
                     pass)) {
        return false;
      }
    }
    return true;
  }
  if (page.imageRotated) {
    ImageBlock block(page.imagePath, page.imageSrcPath, page.imageWidth, page.imageHeight);
    block.setRotated(true, static_cast<int16_t>(pass.job.rotatedReserve));
    return warmImage(block, pass);
  }
  // Same fit the render path computes -- shared helper keeps the cache dims identical.
  int iw = page.imageWidth;
  int ih = page.imageHeight;
  ImageBlock::fitWithin(pass.job.viewportWidth, pass.job.viewportHeight, iw, ih);
  return warmImage(ImageBlock(page.imagePath, page.imageSrcPath, static_cast<int16_t>(iw), static_cast<int16_t>(ih)),
                   pass);
}

bool ReaderImageWarm::warmPageImages(const Page& page, Pass& pass) {
  return std::all_of(page.elements.begin(), page.elements.end(), [&](const auto& el) {
    return el->getTag() != TAG_PageImage || warmImage(static_cast<const PageImage&>(*el).getImageBlock(), pass);
  });
}

bool ReaderImageWarm::warmChapterPage(const int page, Pass& pass) {
  if (pass.job.vertical) {
    const VerticalPage* vp = pass.job.verticalSection->getPage(page);
    return vp && warmPageImages(*vp, pass);
  }
  auto hp = pass.job.section->loadPageAt(page);
  return hp && warmPageImages(*hp, pass);
}

bool ReaderImageWarm::warmRestOfChapter(const int pageCount, Pass& pass) {
  // The rest of the chapter, once per chapter or page size. A cancelled pass goes on where it stopped:
  // a long chapter would otherwise be read from its first page again after every turn. The shown page's
  // grayscale refine goes first; the next render tail resumes.
  const Scope wanted{pass.job.spine, pass.job.viewportWidth, pass.job.viewportHeight, pass.job.fontId,
                     pageCount,      pass.job.vertical};
  if (scope != wanted) {
    scope = wanted;
    nextPage = 0;
  }
  if (!pass.job.refinePending()) {
    for (; nextPage < pageCount; nextPage++) {
      if (!heapOk() || pass.yield.shouldStop() || pass.job.refinePending()) return false;
      pass.skippedForHeap = false;
      if (!warmChapterPage(nextPage, pass)) return false;
      if (pass.skippedForHeap) break;  // not prepared: a later pass tries this page again
    }
  }
  return true;
}

void ReaderImageWarm::warmAdjacentChapter(const int spine, const int budget, Pass& pass) {
  const bool forward = pass.job.forward;
  int visited = 0;
  if (pass.job.vertical) {
    VerticalSection adjacent(pass.job.epub, spine, renderer);
    if (!adjacent.loadSectionFile(pass.job.spec()) || adjacent.pageCount == 0) {
      // Kept: the neighbouring chapter has no section file, i.e. the silent index did not build
      // it and the reader is one turn from a multi-second foreground build.
      LOG_DBG("IWARM", "boundary peek failed: spine %d section not loadable", spine);
      return;
    }
    for (int p = forward ? 0 : adjacent.pageCount - 1; p >= 0 && p < adjacent.pageCount && visited < budget;
         p += forward ? 1 : -1, visited++) {
      if (!heapOk() || pass.yield.shouldStop()) break;
      const VerticalPage* vp = adjacent.getPage(p);
      if (!vp || !warmPageImages(*vp, pass)) break;
    }
    return;
  }
  Section adjacent(pass.job.epub, spine, renderer);
  if (!adjacent.loadSectionFile(pass.job.spec()) || adjacent.pageCount == 0) return;
  for (int p = forward ? 0 : adjacent.pageCount - 1; p >= 0 && p < adjacent.pageCount && visited < budget;
       p += forward ? 1 : -1, visited++) {
    if (!heapOk() || pass.yield.shouldStop()) break;
    auto hp = adjacent.loadPageAt(p);
    if (!hp || !warmPageImages(*hp, pass)) break;
  }
}

void ReaderImageWarm::run(const Job& job, RenderYield& yield) {
  // From the render's start, not the warm's: a press during the page's refresh cancels it too.
  yield.watchFromRenderStart();
  if (yield.shouldStop()) {
    return;  // another render is already queued -- stay out of its way
  }
  if (!heapOk()) {
    return;
  }
  // The page on screen showed a placeholder for a PNG it could not decode in place (see
  // ImageBlock::render): decode it here first, then draw the page again.
  const bool currentPageDeferred = ImageBlock::consumeDeferredDecode();
  if (!currentPageDeferred) lastRedraw = {};
  Pass pass{job, yield};
  int currentPage = 0;
  int pageCount = 0;
  if (job.vertical) {
    if (!job.verticalSection) return;
    currentPage = job.verticalSection->currentPage;
    pageCount = job.verticalSection->pageCount;
  } else {
    if (!job.section) return;
    currentPage = job.section->currentPage;
    pageCount = job.section->pageCount;
  }
  if (pageCount == 0) return;

  // The page on screen showed a placeholder for a PNG it could not decode in place: decode it
  // first and draw the page again; the redraw's own tail resumes the lookahead.
  if (currentPageDeferred) {
    if (warmChapterPage(currentPage, pass)) redrawAfterDeferredDecode(currentPage, pass);
    return;
  }

  ahead.store(true, std::memory_order_relaxed);
  // Building a full-page image cache takes seconds on device (~4.4 s for 464x717), so meeting one
  // cold stalls the turn. Warm in the reader's turn direction first, then one page the other way
  // for a turn back, then the rest of the chapter once, then across the chapter boundary in the turn
  // direction. Cheap to repeat: warmCache() returns AlreadyWarm after a header read.
  constexpr int LOOKAHEAD_PAGES = 8;
  const int direction = job.forward ? 1 : -1;
  int warmedAhead = 0;
  for (int page = currentPage + direction; page >= 0 && page < pageCount && warmedAhead < LOOKAHEAD_PAGES;
       page += direction, warmedAhead++) {
    if (!heapOk() || yield.shouldStop()) return;
    if (!warmChapterPage(page, pass)) return;
  }
  const int behind = currentPage - direction;
  if (behind >= 0 && behind < pageCount) {
    if (!heapOk() || yield.shouldStop()) return;
    if (!warmChapterPage(behind, pass)) return;
  }
  if (!warmRestOfChapter(pageCount, pass)) return;
  const int adjacentSpine = job.spine + direction;
  if (warmedAhead < LOOKAHEAD_PAGES && adjacentSpine >= 0 && adjacentSpine < job.epub->getSpineItemsCount()) {
    warmAdjacentChapter(adjacentSpine, LOOKAHEAD_PAGES - warmedAhead, pass);
  }
}
