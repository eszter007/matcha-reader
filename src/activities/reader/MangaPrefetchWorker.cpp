#include "MangaPrefetchWorker.h"

#include <Arduino.h>
#include <Epub/converters/ImageDecoderFactory.h>
#include <Epub/converters/ImageToFramebufferDecoder.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>

#include <utility>

#include "MangaPageGeometry.h"

namespace {
// Heap floor before a background decode starts: the decoder (~20KB JPEG / ~44KB PNG) plus the
// streaming cache band (<=24KB), with headroom for a foreground render that allocates meanwhile.
constexpr uint32_t HEAP_FLOOR = 60000;

// Prefetch worker stack, in bytes. Mirrors the render task (ActivityManager::begin), which runs
// these same JPEG/PNG decode paths -- the one stack size proven for them on hardware.
constexpr uint32_t TASK_STACK = 8192;
}  // namespace

void MangaPrefetchWorker::start() {
  // Same priority as the loop and render tasks so it timeslices instead of starving either.
  // Creation failure (OOM) just disables prefetching: post() no-ops on a null handle and every
  // render path decodes on demand.
  // Do not spend an 8 KB task stack when that would push a foreground PNG decode below its
  // 60 KB allocation floor. Prefetch is optional; page rendering always has an on-demand path.
  constexpr uint32_t STARTUP_FLOOR = HEAP_FLOOR + TASK_STACK + 8 * 1024;
  if (ESP.getFreeHeap() < STARTUP_FLOOR) {
    taskHandle_ = nullptr;
    LOG_INF("MRA", "Low heap (%u); prefetch disabled to reserve image decoder memory", ESP.getFreeHeap());
  } else if (xTaskCreate(&taskTrampoline, "MangaPrefetch", TASK_STACK, this, 1, &taskHandle_) != pdPASS) {
    taskHandle_ = nullptr;
    LOG_ERR("MRA", "Failed to create prefetch worker; prefetch disabled");
  }
}

void MangaPrefetchWorker::stop() {
  // It may be mid-decode. The exit flag makes the decode's cancel probe abort within one
  // MCU block/scanline (partial tmp dropped by the converter), so this spin is short -- worst
  // case one in-flight SD transaction plus cleanup. Deadlock-free even though ActivityManager's
  // pop path calls onExit() while holding RenderLock: the worker never takes that lock (see the
  // header doc block).
  if (taskHandle_) {
    exitRequested_ = true;
    xTaskNotifyGive(taskHandle_);  // wake it if idle-blocked on the notification
    while (!taskExited_) {
      vTaskDelay(1);
    }
    taskHandle_ = nullptr;
  }
}

void MangaPrefetchWorker::post(Job&& job) {
  // Single-slot queue: refuse while the worker owns the slot (busy) or a finished result hasn't
  // been applied yet (pending) -- overwriting either would break the ownership ping-pong. The
  // caller's done-flag stays false, so the dwell logic simply retries on a later idle tick.
  // No worker (task creation failed in start()): prefetching is disabled; mark nothing.
  if (!taskHandle_ || busy_ || result_.pending) return;
  job_ = std::move(job);
  result_ = Result{};
  busy_ = true;
  xTaskNotifyGive(taskHandle_);
}

void MangaPrefetchWorker::taskTrampoline(void* param) { static_cast<MangaPrefetchWorker*>(param)->taskLoop(); }

void MangaPrefetchWorker::taskLoop() {
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (exitRequested_) break;
    if (!busy_) continue;  // spurious/coalesced notification with no job posted
    if (job_.isPanel) {
      warmPanel();
    } else {
      warmPage();
    }
    // Release the job slot LAST: the loop task treats busy==false as "job+result are mine".
    busy_ = false;
  }
  // Self-terminate. The exited flag is the join signal for stop(); nothing on this task may
  // touch the worker after setting it.
  taskExited_ = true;
  vTaskDelete(nullptr);
}

bool MangaPrefetchWorker::shouldCancel(const void* selfPtr) {
  const auto* self = static_cast<const MangaPrefetchWorker*>(selfPtr);
  // Exit: the activity is tearing down. renderActive_: a real render is running -- the
  // foreground work the background warm must never compete with.
  if (!self->exitRequested_ && !self->renderActive_) return false;
  self->cancelled_ = true;
  return true;
}

void MangaPrefetchWorker::warmPage() {
  cancelled_ = false;
  result_.pending = true;  // every exit path below hands a result (possibly a deferral) back
  // Defer, don't consume, while a render is active or teardown started: completed stays false,
  // so the loop retries after the next dwell.
  if (shouldCancel(this)) return;
  if (Storage.exists(job_.cachePath.c_str())) {
    result_.completed = true;  // already warm (e.g. persisted from a prior session)
    return;
  }
  if (ESP.getMaxAllocHeap() < HEAP_FLOOR) {
    // Under memory pressure skip permanently for this page (the page turn decodes on demand).
    result_.completed = true;
    return;
  }
  ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(job_.imgPath);
  ImageDimensions dims = {0, 0};
  if (!decoder || !decoder->getDimensions(job_.imgPath, dims) || dims.width <= 0 || dims.height <= 0) {
    result_.completed = true;  // undecodable page: give up
    return;
  }
  LOG_DBG("MRA", "Prefetch worker: warming page cache %s", job_.cachePath.c_str());
  const FullPageGeom g = computeFullPageGeom(dims.width, dims.height, job_.screenW, job_.screenH);
  RenderConfig config;
  config.x = g.x;
  config.y = g.y;
  config.maxWidth = g.screenW;
  config.maxHeight = g.screenH;
  config.useGrayscale = true;
  config.useDithering = true;
  config.whitenPaper = true;
  decodeAndPublish(*decoder, config);
}

void MangaPrefetchWorker::warmPanel() {
  cancelled_ = false;
  result_.pending = true;  // every exit path below hands a result (possibly a deferral) back
  if (shouldCancel(this)) return;

  if (Storage.exists(job_.cachePath.c_str())) {
    // Pixel cache already warm (commonly persisted from a prior session), but the panelDims slot
    // may still be unprobed -- so the eventual panel entry would parse the crop header on the
    // render hot path even though the pixels are cached. Probe the header once here and hand the
    // dims back for the loop task to publish, so entry is a pure cache read. (Reading the slot to
    // skip an already-done probe would need RenderLock, which this task must never take -- so we
    // probe unconditionally: at worst one redundant header parse per panel per page, off-hot-path.)
    const ImageToFramebufferDecoder* warmDecoder = ImageDecoderFactory::getDecoder(job_.imgPath);
    // Defensive: getDecoder returns null only for an unsupported extension (decoder instances
    // are static, no allocation involved) -- leave the slot unprobed. Only a non-null decoder
    // whose header parse fails is a genuinely bad crop worth caching as -1.
    if (warmDecoder) {
      ImageDimensions warmDims = {0, 0};
      const bool warmOk =
          warmDecoder->getDimensions(job_.imgPath, warmDims) && warmDims.width > 0 && warmDims.height > 0;
      result_.dims = warmOk ? PanelCropDims{warmDims.width, warmDims.height} : PanelCropDims{-1, -1};
      result_.dimsValid = true;
    }
    result_.completed = true;
    return;
  }
  if (!Storage.exists(job_.imgPath.c_str())) {
    // Confirmed missing crop file (full-page panel like a cover/splash): cache -1 so a later
    // render entry falls back without re-probing the SD.
    result_.dims = {-1, -1};
    result_.dimsValid = true;
    result_.completed = true;
    return;
  }
  ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(job_.imgPath);  // non-const: decodes
  if (!decoder) {
    // Defensive: getDecoder returns null only for an unsupported extension. Finish the job
    // without poisoning the dims slot; the panel-entry render re-probes if ever hit.
    result_.completed = true;
    return;
  }
  if (ESP.getMaxAllocHeap() < HEAP_FLOOR) {
    result_.completed = true;  // memory pressure: skip for this slot
    return;
  }
  ImageDimensions dims = {0, 0};
  const bool dimsOk = decoder->getDimensions(job_.imgPath, dims) && dims.width > 0 && dims.height > 0;
  result_.dims = dimsOk ? PanelCropDims{dims.width, dims.height} : PanelCropDims{-1, -1};
  result_.dimsValid = true;
  if (!dimsOk) {
    result_.completed = true;
    return;
  }
  LOG_DBG("MRA", "Prefetch worker: warming panel cache %s", job_.cachePath.c_str());
  const PanelGeom g = computePanelGeom(dims.width, dims.height, job_.screenW, job_.screenH, job_.rotatePanels);
  RenderConfig config;
  config.x = g.x;
  config.y = g.y;
  config.maxWidth = g.fitW;
  config.maxHeight = g.fitH;
  config.useExactDimensions = true;
  config.allowUpscale = true;  // same panel geometry as the on-screen render
  config.useGrayscale = true;
  config.useDithering = true;
  config.whitenPaper = true;
  decodeAndPublish(*decoder, config);
}

void MangaPrefetchWorker::decodeAndPublish(ImageToFramebufferDecoder& decoder, RenderConfig& config) {
  config.cacheOnly = true;
  config.shouldCancel = &shouldCancel;
  config.cancelCtx = this;
  // Decode into a private tmp and publish by rename -- see the header doc block for why writing
  // the real path directly could collide with a foreground render caching the same asset.
  const std::string tmpPath = job_.cachePath + ".tmp";
  config.cachePath = tmpPath;
  [[maybe_unused]] const GfxRenderer::PhysicalScope physical(renderer);  // the job's sizes are panel pixels
  if (decoder.decodeToFramebuffer(job_.imgPath, renderer, config)) {
    // SdFat rename fails (O_CREAT|O_EXCL) if the destination exists -- exactly what we want when
    // a foreground render published the real cache first. Losing the race just drops our tmp.
    // Any OTHER rename failure (I/O error, card full) leaves no cache; the job is still marked
    // completed rather than retried: the done flags mean "stop warming this asset", NOT "cache
    // guaranteed present" -- every render path probes the cache file itself and falls back to an
    // on-demand decode, and retrying on a failing/full card would churn the worker forever.
    // Same give-up-once policy as a decode failure below; log it so it isn't silent.
    if (!Storage.rename(tmpPath.c_str(), job_.cachePath.c_str())) {
      if (!Storage.exists(job_.cachePath.c_str())) {
        LOG_ERR("MRA", "Prefetch cache publish failed: %s", job_.cachePath.c_str());
      }
      Storage.remove(tmpPath.c_str());
    }
    result_.completed = true;
  } else if (!cancelled_) {
    // Genuine decode failure (not a cancellation): give up for this asset.
    // The converter already dropped its partial tmp.
    result_.completed = true;
  }
  // Cancelled: completed stays false -> the loop re-posts after the next dwell.
}
