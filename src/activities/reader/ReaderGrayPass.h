#pragma once

#include <HalMemory.h>

#include <cstddef>
#include <cstdint>

#include "CallRef.h"

class GfxRenderer;

// The grayscale pass over the B/W page already on the glass: both planes are drawn by `draw` and shown
// with one gray waveform. The controller is then re-synced from the B/W framebuffer for the next
// differential turn. A cancelled pass shows nothing. Render task only, with the render lock held.
class ReaderGrayPass {
 public:
  using Draw = CallRef<void>;  // draws the page into the current plane
  using Cancel = CallRef<bool>;

  struct Spec {
    // Band uploads, or whole frames with the B/W page parked. Taken from the capabilities of the
    // grayscale mode in use (an absolute mode can lack strips where the overlay mode has them).
    bool strips = true;
    int stripRows = 80;            // preferred band height; falls back to 80 when the scratch won't fit
    uint8_t clear = 0x00;          // plane background: 0x00 overlay masks, 0xFF absolute planes
    bool absolute = false;         // an absolute base already started: abort it if no plane is drawn
    bool resyncIfSkipped = false;  // re-sync the controller even when no plane could be drawn
  };

  // When each step of runBuffered() ended, for the log.
  struct BufferedTimes {
    unsigned long drawn = 0;
    unsigned long waited = 0;
    unsigned long written = 0;
    unsigned long displayed = 0;
    unsigned long synced = 0;
  };
  struct BufferedResult {
    int buffers = 0;  // planes held in memory; 0: no memory, nothing was drawn
    bool cancelled = false;
    BufferedTimes times;
  };

  explicit ReaderGrayPass(GfxRenderer& renderer) : renderer(renderer) {}

  // Strip panels upload band by band from a small scratch; panels without strip uploads (UC8279: X4 Pro,
  // X4C) take whole frames with the B/W page parked meanwhile. `cancel` is polled between bands and planes.
  // The refresh counter is the reader's: a failed absolute pass shows the B/W page with a normal refresh.
  void run(const Spec& spec, const Draw& draw, const Cancel& cancel, int& pagesUntilFullRefresh);

  // Overlay planes for strip panels, drawn into whole-plane buffers while the B/W refresh is still running;
  // only the uploads wait for it. refreshRunning: one is, so internal RAM may be spent on the buffers where
  // there is no PSRAM. onePass: `draw` gives the same page for both planes, so it can draw them together.
  // With `buffers` 0 in the result the caller uses run().
  BufferedResult runBuffered(bool refreshRunning, bool onePass, const Draw& draw, const Cancel& cancel);

#ifdef BOARD_HAS_PSRAM
  // Both planes from one `draw` into PSRAM, shown when the B/W refresh ends. Not cancellable. False when
  // PSRAM can't hold the planes or `draw` returns false: nothing reaches the panel and the mode is B/W.
  bool showOnePass(const CallRef<bool>& draw);
#endif

 private:
  enum class Planes : uint8_t { Uploaded, Cancelled, NoMemory };
  Planes uploadStrips(const Spec& spec, const Draw& draw, const Cancel& cancel);
  Planes uploadFrames(const Spec& spec, const Draw& draw, const Cancel& cancel);
  void skip(const Spec& spec, int& pagesUntilFullRefresh);
  // One plane into a whole-plane buffer without touching the controller. False when cancelled.
  bool drawPlane(bool lsbPlane, uint8_t* buffer, int stripRows, const Draw& draw, const Cancel& cancel);

  GfxRenderer& renderer;
#ifdef BOARD_HAS_PSRAM
  // Reused for this reader's lifetime; never consumes internal RAM.
  HalMemory::PsramBuffer grayPlanes;
  size_t grayPlaneCapacity = 0;
  // Two planes of planeBytes each in grayPlanes; false when PSRAM cannot hold them.
  bool ensureGrayPlanes(size_t planeBytes);
#endif
};
