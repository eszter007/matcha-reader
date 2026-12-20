#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>
#include <string>

class GfxRenderer;
class ImageToFramebufferDecoder;
struct RenderConfig;

struct PanelCropDims {
  // Sentinels: 0 = not probed yet (probe on next need); -1 = crop known missing/invalid
  // (never re-probe -- render falls back to full page without touching the SD).
  int w = 0, h = 0;
};

// Warms pixel caches (next page / panels) of MangaReaderActivity on a task of its own. A decode
// takes ~1s, and on the loop task that would stop gpio.update(): button edges are events, not
// queued state, so presses AND releases inside that window would be lost.
//
// Design rules (each one is a hard invariant, not a preference):
//  * The worker is LOCK-FREE: it never takes RenderLock. ActivityManager's pop path calls
//    onExit() while HOLDING RenderLock, and onExit() joins this worker through stop() -- a worker
//    blocked on that same lock would deadlock the join. Consequently the worker also never touches the
//    renderer: decodes run cacheOnly (see RenderConfig), and geometry comes from the pure
//    computeFullPageGeom/computePanelGeom helpers with the screen dims the job carries.
//  * Results are handed BACK to the loop task (hasResult/result/releaseResult), which owns the
//    locked-write discipline for its panel dims and the done-flags. The worker never writes them.
//  * The worker decodes into cachePath + ".tmp" and publishes by rename. A real render may
//    decode-and-cache the SAME asset concurrently (it streams to the real path); two write
//    handles on one FAT file corrupt the volume. SdFat's rename opens the destination
//    O_CREAT|O_EXCL (verified, SdFat 2.3.1 FatFile::rename), so publish fails cleanly if the
//    render got there first -- the worker then just deletes its tmp.
//  * Cancellation: the decode's per-block cancel probe checks exitRequested_ and renderActive_.
//    The moment a real render starts (or the activity exits), the decode
//    aborts within one MCU block/scanline and its partial tmp is dropped -- so a background
//    warm never competes with a foreground render for CPU/SD beyond a few ms.
//  * Single-slot job queue with strict ownership ping-pong: the loop task writes job_ and result_
//    only while busy_ is false and no result is pending; the worker touches them only between the notify that follows
//    busy=true and its own busy=false. The strings/struct members therefore need no locking of their own.
//  * Job::gen stamps jobs with the reader's page generation, so the reader drops the result of a
//    warm that was posted for an earlier page.
class MangaPrefetchWorker {
 public:
  struct Job {
    bool isPanel = false;
    bool isFirstPanel = false;  // which done-flag a panel job resolves
    int panelIdx = -1;
    uint32_t gen = 0;          // pageGeneration at post time
    int screenW = 0;           // base (unrotated) screen dims captured at post time --
    int screenH = 0;           //   inputs to the pure geometry helpers
    bool rotatePanels = true;  // setting captured with geometry inputs
    std::string imgPath;       // page image or panel crop
    std::string cachePath;     // real .2bp target; worker writes cachePath + ".tmp", publishes by rename
  };

  struct Result {
    bool pending = false;    // worker sets before clearing busy; loop clears after applying
    bool completed = false;  // job reached a terminal state (vs deferred/cancelled -> retry later)
    bool dimsValid = false;  // panel jobs: publish dims for job.panelIdx
    PanelCropDims dims{};
  };

  // renderActive is true while the reader renders; it must outlive the running task.
  MangaPrefetchWorker(GfxRenderer& renderer, const std::atomic<bool>& renderActive)
      : renderer(renderer), renderActive_(renderActive) {}

  // All of these are for the loop task. Without enough heap for the task, start() leaves it off and
  // post() does nothing. One start() per object: stop() is final.
  void start();
  // Ends the task and waits for it. Safe with RenderLock held.
  void stop();
  // Ignored while a job runs or a result waits; the caller posts again on a later tick.
  void post(Job&& job);

  // A finished job waits here with its result until releaseResult() frees the slot.
  bool hasResult() const { return !busy_ && result_.pending; }
  const Job& job() const { return job_; }
  const Result& result() const { return result_; }
  void releaseResult() { result_.pending = false; }

 private:
  GfxRenderer& renderer;
  // Set while render() runs. The input loop also takes RenderLock briefly on every tick to read
  // touch, so RenderLock::peek() alone would cancel nearly every background decode.
  const std::atomic<bool>& renderActive_;
  TaskHandle_t taskHandle_ = nullptr;
  std::atomic<bool> exitRequested_{false};
  // Set by shouldCancel() when it asked for an abort, so a decode that stopped for a
  // render that has since finished is retried instead of recorded as a failure.
  mutable std::atomic<bool> cancelled_{false};
  std::atomic<bool> taskExited_{false};
  std::atomic<bool> busy_{false};
  Job job_;
  Result result_;

  static void taskTrampoline(void* param);
  void taskLoop();
  static bool shouldCancel(const void* selfPtr);
  void warmPage();
  void warmPanel();
  // Adds the cache target and cancel probe to config, then decodes the job's image.
  void decodeAndPublish(ImageToFramebufferDecoder& decoder, RenderConfig& config);
};
