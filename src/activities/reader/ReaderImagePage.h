#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "CallRef.h"
#include "ReaderGrayPass.h"

class GfxRenderer;
class RenderYield;

// A page with images, horizontal or vertical: B/W at once, grays once the reader rests on the page, or
// -- with an absolute waveform -- right behind its base. present() leaves the grays queued, the main loop
// asks for them when the page has rested, and the next render of the page is that refine.
// Except for present() no call needs the render lock. Pages are named by keyFor().
class ReaderImagePage {
 public:
  static constexpr uint32_t NONE = UINT32_MAX;
  static uint32_t keyFor(const int spine, const int page) {
    return (static_cast<uint32_t>(spine) << 16) | static_cast<uint16_t>(page);
  }
  // A 1-bit BMP has no gray tones for the planes to lift, and the BMP decoder writes no pixel
  // cache, so a gray pass would re-decode it from SD for no visible change.
  static bool hasGrayTones(const std::string& imagePath);

  ReaderImagePage(GfxRenderer& renderer, RenderYield& yield, ReaderGrayPass& grayPass)
      : renderer(renderer), yield(yield), grayPass(grayPass) {}

  struct Spec {
    uint32_t key = NONE;
    bool refineOnly = false;  // this render IS the idle refine: the B/W page is already on the glass
    bool absolute = false;    // UC8279 absolute quality waveform: base and planes in one go
    // Start the B/W refresh and return; the caller waits for it (waitRefreshComplete) after the work
    // it overlaps. Only valid where an async refresh can be the later gray pass's base (asyncBase).
    bool asyncBw = false;
    ReaderGrayPass::Spec gray;
  };
  // The reader's refresh bookkeeping, which present() reads and changes.
  struct Refresh {
    int& pagesUntilFull;
    bool& forced;
  };
  // Render task. drawPage puts the B/W page (status bar included) into the framebuffer; drawPlanes draws
  // one gray plane. Both run on the refine too: the B/W page is the baseline the re-sync reads from.
  // wantsGray says whether anything on the page has gray tones. It is asked after drawPage: a first view
  // extracts its images while drawing, and only then can they be probed.
  void present(const Spec& spec, const CallRef<void>& drawPage, const CallRef<void>& drawPlanes,
               const CallRef<bool>& wantsGray, const Refresh& refresh);

  // Render task: the page is on the glass in B/W. Queues its grays if it has any, or the redraw after a failed
  // decode. present() does this itself; for a page drawn without it.
  void queueGrays(uint32_t key, bool grayTones);
  // The page whose grays are queued, or NONE.
  uint32_t queued() const { return queuedKey.load(std::memory_order_relaxed); }
  // Main loop: the queued page has rested. False when a press or a render came first; otherwise the
  // caller asks for a render. When the B/W pass could not decode a picture for lack of heap, that
  // render draws the whole page again, once.
  bool requestQueued(uint32_t key);
  // Render task: whether this render is the refine asked for. Forgets the request.
  bool takeRequest(const uint32_t key) { return requestedKey.exchange(NONE, std::memory_order_relaxed) == key; }
  // The grays are queued or asked for: slow work on the render task yields to them.
  bool pending() const { return queued() != NONE || requestedKey.load(std::memory_order_relaxed) != NONE; }
  // Neither any more. True when they were still queued: the image's pixel cache was kept for them alone.
  bool cancel();

 private:
  GfxRenderer& renderer;
  RenderYield& yield;
  ReaderGrayPass& grayPass;
  std::atomic<uint32_t> queuedKey{NONE};
  std::atomic<uint32_t> requestedKey{NONE};
  // The page last redrawn in full because its B/W pass could not decode an image.
  std::atomic<uint32_t> retriedKey{NONE};
  std::atomic<bool> retryRequested{false};  // the next image-page render is that redraw
};
