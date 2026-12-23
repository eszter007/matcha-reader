#include "ReaderImagePage.h"

#include <Epub/blocks/ImageBlock.h>
#include <Epub/converters/BmpToFramebufferConverter.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <Logging.h>

#include "RenderYield.h"
#include "activities/reader/ReaderUtils.h"

bool ReaderImagePage::hasGrayTones(const std::string& imagePath) {
  return !(FsHelpers::hasBmpExtension(imagePath) && BmpToFramebufferConverter::isMonochromeStatic(imagePath));
}

bool ReaderImagePage::cancel() {
  const bool wasQueued = queuedKey.exchange(NONE, std::memory_order_relaxed) != NONE;
  requestedKey.store(NONE, std::memory_order_relaxed);
  return wasQueued;
}

void ReaderImagePage::queueGrays(const uint32_t key, const bool grayTones) {
  // A failed decode queues the idle step too, even without grays: requestQueued() has the page drawn again then.
  if ((grayTones && renderer.grayscaleCapabilities().supported()) || ImageBlock::renderHadDecodeFailure()) {
    queuedKey.store(key, std::memory_order_relaxed);
  }
}

bool ReaderImagePage::requestQueued(const uint32_t key) {
  uint32_t expected = key;
  if (!queuedKey.compare_exchange_strong(expected, NONE, std::memory_order_relaxed)) return false;
  // A refine only adds gray tones to the picture already on the glass. When the B/W pass could
  // not decode an image for lack of heap, there is none: draw the whole page again, once.
  if (ImageBlock::renderHadDecodeFailure() && retriedKey.load(std::memory_order_relaxed) != key) {
    retriedKey.store(key, std::memory_order_relaxed);
    retryRequested.store(true, std::memory_order_relaxed);
  } else {
    requestedKey.store(key, std::memory_order_relaxed);
  }
  return true;
}

void ReaderImagePage::present(const Spec& spec, const CallRef<void>& drawPage, const CallRef<void>& drawPlanes,
                              const CallRef<bool>& wantsGray, const Refresh& refresh) {
  const auto cancel = [this] { return yield.shouldStop(); };
  // Every render draws the B/W page: the idle refine needs it in the framebuffer as the baseline
  // the planes' re-sync reads from (renderPage() cleared it), without driving the panel again.
  drawPage();
  const bool grayTones = wantsGray();
  if (spec.refineOnly) {
    // The B/W image is already a valid picture on the glass and the refine re-reads the pixel cache
    // several times: abandon it the instant the reader turns the page.
    yield.watchFromNow();
    if (grayTones && !cancel())
      grayPass.run(spec.gray, drawPlanes, ReaderGrayPass::Cancel(cancel), refresh.pagesUntilFull);
    ImageBlock::releaseRenderCache();
    if (grayTones) refresh.pagesUntilFull = 1;
    return;
  }

  // A FAST pass is differential: it only drives pixels that differ from the controller's previous
  // frame, so it cannot replace what is on the glass when that frame is not the previous page.
  // Three cases need the clean HALF base: the reader's first paint (refresh.pagesUntilFull == 0;
  // deep-sleep wake discards controller RAM, leaving the sleep screen on the panel -- #237), a
  // manual refresh, and gray planes from a preceding image page still sitting in that RAM (the
  // new image would be diffed against a gray plane and the old picture stay visible under it).
  const bool cleanBase = refresh.forced || refresh.pagesUntilFull == 0 || renderer.panelHasGrayPlanes();
  refresh.forced = false;
  const auto baseMode = cleanBase ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH;

  if (spec.absolute) {
    // UC8279: the absolute quality waveform takes its planes straight after the base.
    if (!renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute, baseMode)) {
      LOG_ERR("ERS", "Could not start absolute image page; displaying B/W");
      ReaderUtils::displayWithRefreshCycle(renderer, refresh.pagesUntilFull);
      return;
    }
    yield.watchFromNow();
    grayPass.run(spec.gray, drawPlanes, ReaderGrayPass::Cancel(cancel), refresh.pagesUntilFull);
    refresh.pagesUntilFull = 1;
    return;
  }

  // The final image in one pass (no blank-white intermediate: it read as a flash on full-page
  // images); the grays follow once the reader rests on the page, so flipping through illustrations
  // costs one refresh each.
  if (spec.asyncBw) {
    renderer.displayBufferAsync(baseMode);
  } else {
    renderer.displayBuffer(baseMode);
  }
  // Only the retry's own render keeps the page from being retried again.
  if (!retryRequested.exchange(false, std::memory_order_relaxed)) {
    retriedKey.store(NONE, std::memory_order_relaxed);
  }
  queueGrays(spec.key, grayTones);
  // Gray charge in the image region needs the HALF ghost-cleanup on the next page (#2190). An image
  // with no gray tones leaves none: normal cadence.
  if (grayTones) refresh.pagesUntilFull = 1;
}
