#include "ReaderGrayPass.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>

#include <memory>

#include "activities/reader/ReaderUtils.h"

void ReaderGrayPass::run(const Spec& spec, const Draw& draw, const Cancel& cancel, int& pagesUntilFullRefresh) {
  const auto t0 = millis();
  renderer.waitRefreshComplete();  // the plane writes need the panel idle
  const Planes planes = spec.strips ? uploadStrips(spec, draw, cancel) : uploadFrames(spec, draw, cancel);
  if (planes == Planes::NoMemory) {
    skip(spec, pagesUntilFullRefresh);
    return;
  }
  bool cancelled = planes == Planes::Cancelled;
  const auto tDisplay = millis();
  // One more look before the waveform: a key pressed while the last plane was uploading would
  // otherwise wait out the whole gray refresh.
  if (!cancelled && cancel()) cancelled = true;
  // After displayGrayBuffer, not before: setRenderMode(BW) cancels an unfinished absolute pass and
  // would discard the planes just uploaded. When cancelled, it is that wanted cleanup.
  if (!cancelled) renderer.displayGrayBuffer();
  renderer.setRenderMode(GfxRenderer::BW);
  const auto tResync = millis();
  // Re-sync controller RAM from the B/W page for the next differential turn (the full-frame path
  // first puts the parked page back).
  if (spec.strips) {
    renderer.cleanupGrayscaleWithFrameBuffer();
  } else {
    renderer.restoreBwBuffer();
  }
  LOG_DBG("ERS", "Gray pass (%s): planes=%lums display=%lums resync=%lums cancelled=%d",
          spec.strips ? "strips" : "full frame", tDisplay - t0, tResync - tDisplay, millis() - tResync, cancelled);
}

void ReaderGrayPass::skip(const Spec& spec, int& pagesUntilFullRefresh) {
  LOG_ERR("ERS", "Grayscale pass skipped (%s); page stays B/W",
          spec.strips ? "no strip scratch" : "B/W page could not be parked");
  // An absolute base whose planes will now never arrive is cancelled by the switch back to BW.
  // It may not have shown the page, so the B/W page is pushed instead.
  if (spec.absolute) {
    renderer.setRenderMode(GfxRenderer::BW);
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  }
  if (spec.resyncIfSkipped) renderer.cleanupGrayscaleWithFrameBuffer();
}

ReaderGrayPass::Planes ReaderGrayPass::uploadStrips(const Spec& spec, const Draw& draw, const Cancel& cancel) {
  const int gh = renderer.getDisplayHeight();
  const int gwBytes = renderer.getDisplayWidthBytes();
  int stripRows = spec.stripRows;
  std::unique_ptr<uint8_t[]> scratch;
  uint8_t* band = nullptr;
#ifdef BOARD_HAS_PSRAM
  // One whole-plane band draws the page once per plane, not once per strip.
  if (ensureGrayPlanes(static_cast<size_t>(gwBytes) * gh)) {
    band = grayPlanes.get();
    stripRows = gh;
  }
#endif
  // cppcheck-suppress knownConditionTrueFalse ; constant only on boards without PSRAM
  if (!band) {
    scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * stripRows);
    if (!scratch && stripRows > 80) {
      stripRows = 80;
      scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * stripRows);
    }
    if (!scratch) return Planes::NoMemory;
    band = scratch.get();
  }
  // Bands may be streamed in any order: X4 windows each via setRamArea, X3 via PTL.
  for (int plane = 0; plane < 2; plane++) {
    const bool lsb = plane == 0;
    renderer.setRenderMode(lsb ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
    for (int y = 0; y < gh; y += stripRows) {
      if (cancel()) return Planes::Cancelled;
      const int rows = (gh - y < stripRows) ? (gh - y) : stripRows;
      renderer.beginStripTarget(band, y, rows);
      renderer.clearScreen(spec.clear);
      draw();
      renderer.endStripTarget();
      renderer.writeGrayscalePlaneStrip(lsb, band, y, rows);
    }
  }
  return Planes::Uploaded;
}

ReaderGrayPass::Planes ReaderGrayPass::uploadFrames(const Spec& spec, const Draw& draw, const Cancel& cancel) {
  if (!renderer.storeBwBuffer()) return Planes::NoMemory;
  for (int plane = 0; plane < 2; plane++) {
    const bool lsb = plane == 0;
    renderer.clearScreen(spec.clear);
    renderer.setRenderMode(lsb ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
    // Checked again after the draw: a key pressed meanwhile skips the upload and the waveform.
    if (cancel()) return Planes::Cancelled;
    draw();
    if (cancel()) return Planes::Cancelled;
    if (lsb) {
      renderer.copyGrayscaleLsbBuffers();
    } else {
      renderer.copyGrayscaleMsbBuffers();
    }
  }
  return Planes::Uploaded;
}

bool ReaderGrayPass::drawPlane(const bool lsbPlane, uint8_t* buffer, const int stripRows, const Draw& draw,
                               const Cancel& cancel) {
  const int gh = renderer.getDisplayHeight();
  const int gwBytes = renderer.getDisplayWidthBytes();
  renderer.setRenderMode(lsbPlane ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
  for (int y = 0; y < gh; y += stripRows) {
    if (cancel()) return false;
    const int rows = (gh - y < stripRows) ? (gh - y) : stripRows;
    renderer.beginStripTarget(buffer + static_cast<size_t>(y) * gwBytes, y, rows);
    renderer.clearScreen(0x00);
    draw();
    renderer.endStripTarget();
  }
  return true;
}

ReaderGrayPass::BufferedResult ReaderGrayPass::runBuffered(const bool refreshRunning,
                                                           [[maybe_unused]] const bool onePass, const Draw& draw,
                                                           const Cancel& cancel) {
  BufferedResult result;
  const int gh = renderer.getDisplayHeight();
  const size_t planeBytes = static_cast<size_t>(renderer.getDisplayWidthBytes()) * gh;
  int stripRows = 80;
  uint8_t* lsbPlaneBuf = nullptr;
  uint8_t* msbPlaneBuf = nullptr;
#ifdef BOARD_HAS_PSRAM
  if (ensureGrayPlanes(planeBytes)) {
    stripRows = gh;  // whole planes fit in PSRAM: one band each
    lsbPlaneBuf = grayPlanes.get();
    msbPlaneBuf = grayPlanes.get() + planeBytes;
  }
#endif

  // Tiered on heap pressure: two plane buffers hide both plane renders
  // inside the refresh wait; one hides the LSB render (its buffer is reused
  // for MSB after streaming); none falls back to the strip-scratch flow with
  // no overlap. Each buffer is only attempted when it leaves ~60 KB free so
  // the pass never starves concurrent allocations: the next page re-render
  // allocates through throwing std::string paths that abort() on OOM under
  // -fno-exceptions, so a plane buffer that "fits" but eats the render
  // headroom is worse than the strip fallback. Blocking panels skip the
  // buffers entirely (nothing to overlap).
  constexpr size_t PLANE_BUF_HEADROOM = 60000;
  // Free-heap alone ignores fragmentation: taking the largest block for a
  // plane can leave only slivers behind even when total headroom looks fine.
  // Require the block to fit the plane with 16 KB contiguous to spare, which
  // also keeps the advance-table batch scratch viable mid-render (same
  // rationale as BACKGROUND_BUILD_MIN_MAX_ALLOC).
  constexpr size_t PLANE_BUF_MAX_ALLOC_RESERVE = 16 * 1024;
  const auto planeBufFits = [planeBytes] {
    return ESP.getFreeHeap() >= planeBytes + PLANE_BUF_HEADROOM &&
           ESP.getMaxAllocHeap() >= planeBytes + PLANE_BUF_MAX_ALLOC_RESERVE;
  };
  auto internalLsb =
      // cppcheck-suppress knownConditionTrueFalse ; constant only on boards without PSRAM
      (!lsbPlaneBuf && refreshRunning && planeBufFits()) ? makeUniqueNoThrow<uint8_t[]>(planeBytes) : nullptr;
  auto internalMsb = (internalLsb && planeBufFits()) ? makeUniqueNoThrow<uint8_t[]>(planeBytes) : nullptr;
  if (internalLsb) {
    lsbPlaneBuf = internalLsb.get();
    msbPlaneBuf = internalMsb.get();
  }
  if (!lsbPlaneBuf) return result;
  result.buffers = msbPlaneBuf ? 2 : 1;

  bool cancelled = false;
#ifdef BOARD_HAS_PSRAM
  if (grayPlanes && onePass) {
    renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
    renderer.beginGrayPairTarget(lsbPlaneBuf, msbPlaneBuf, gh);
    renderer.clearScreen(0x00);
    draw();
    renderer.endStripTarget();
  } else
#endif
  {
    cancelled = !drawPlane(true, lsbPlaneBuf, stripRows, draw, cancel);
    if (!cancelled && msbPlaneBuf) cancelled = !drawPlane(false, msbPlaneBuf, stripRows, draw, cancel);
  }
  result.times.drawn = millis();

  renderer.waitRefreshComplete();
  result.times.waited = millis();

  if (!cancelled) cancelled = cancel();
  if (!cancelled) {
    renderer.writeGrayscalePlaneStrip(true, lsbPlaneBuf, 0, gh);
    cancelled = msbPlaneBuf ? cancel() : !drawPlane(false, lsbPlaneBuf, stripRows, draw, cancel);
    if (!cancelled) renderer.writeGrayscalePlaneStrip(false, msbPlaneBuf ? msbPlaneBuf : lsbPlaneBuf, 0, gh);
  }
  result.times.written = millis();

  if (!cancelled && !cancel()) {
    renderer.displayGrayBuffer();
  } else {
    cancelled = true;
  }
  // After displayGrayBuffer, as in run().
  renderer.setRenderMode(GfxRenderer::BW);
  result.times.displayed = millis();

  // The B/W framebuffer is intact: re-sync controller RAM for the next differential turn directly from it.
  renderer.cleanupGrayscaleWithFrameBuffer();
  result.times.synced = millis();
  result.cancelled = cancelled;
  return result;
}

#ifdef BOARD_HAS_PSRAM
bool ReaderGrayPass::showOnePass(const CallRef<bool>& draw) {
  const int gh = renderer.getDisplayHeight();
  const size_t planeBytes = static_cast<size_t>(renderer.getDisplayWidthBytes()) * gh;
  if (!ensureGrayPlanes(planeBytes)) return false;
  uint8_t* lsb = grayPlanes.get();
  uint8_t* msb = lsb + planeBytes;

  const auto t0 = millis();
  renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
  renderer.beginGrayPairTarget(lsb, msb, gh);
  renderer.clearScreen(0x00);
  const bool drawn = draw();
  renderer.endStripTarget();
  if (!drawn) {
    renderer.setRenderMode(GfxRenderer::BW);
    return false;
  }
  const auto tDraw = millis();
  renderer.waitRefreshComplete();
  renderer.writeGrayscalePlaneStrip(true, lsb, 0, gh);
  renderer.writeGrayscalePlaneStrip(false, msb, 0, gh);
  renderer.displayGrayBuffer();
  renderer.setRenderMode(GfxRenderer::BW);
  renderer.cleanupGrayscaleWithFrameBuffer();
  LOG_DBG("MRA", "Gray one pass: draw=%lums total=%lums", tDraw - t0, millis() - t0);
  return true;
}

bool ReaderGrayPass::ensureGrayPlanes(const size_t planeBytes) {
  if (!grayPlanes || grayPlaneCapacity < planeBytes) {
    grayPlanes.reset();
    grayPlaneCapacity = 0;
    grayPlanes = HalMemory::allocatePsram(2 * planeBytes);
    if (grayPlanes) grayPlaneCapacity = planeBytes;
  }
  return static_cast<bool>(grayPlanes);
}
#endif
