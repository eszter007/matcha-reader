#pragma once

#include <Epub/blocks/ImageBlock.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "CallRef.h"

class Epub;
class GfxRenderer;
class Page;
class RenderYield;
class Section;
class VerticalSection;
struct ReaderRenderSpec;
struct VerticalPage;

// Prepares the pictures of the pages around the reader once a page is fully displayed: their .pxc pixel
// caches (ImageBlock::warmCache, a decode that draws nothing), so landing on a full-page illustration is
// a cache read instead of a multi-second decode. It runs at the tail of render(), still holding the
// render lock, and gives way to input between decode blocks (RenderYield).
class ReaderImageWarm {
 public:
  explicit ReaderImageWarm(GfxRenderer& renderer) : renderer(renderer) {}

  // One run. The references are only used during it.
  // cppcheck-suppress-begin uninitMemberVarNoCtor ; references: a Job without them does not compile
  struct Job {
    const std::shared_ptr<Epub>& epub;
    int spine = 0;
    // The open chapter; the one of the page's direction may be null.
    Section* section = nullptr;
    VerticalSection* verticalSection = nullptr;
    bool vertical = false;
    uint16_t viewportWidth = 0;
    uint16_t viewportHeight = 0;
    int fontId = 0;
    uint8_t rotatedReserve = 0;             // kept free at the bottom of a rotated picture page
    bool forward = true;                    // the direction of the last turn
    const CallRef<ReaderRenderSpec>& spec;  // the layout of the neighbouring chapter's pages
    const CallRef<bool>& refinePending;     // a gray refine of the shown page waits for this task
    const CallRef<void>& redraw;            // asks for another render of the shown page
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor
  void run(const Job& job, RenderYield& yield);

  void renderStarted() { ahead.store(false, std::memory_order_relaxed); }
  // Set from when run() prepares pages not on screen until the next render: an automatic turn may stop
  // it. Any task.
  bool workingAhead() const { return ahead.load(std::memory_order_relaxed); }

 private:
  // The chapter whose pictures were visited page by page, so later runs only check the pages around the
  // reader.
  struct Scope {
    int spine = -1;
    uint16_t width = 0;
    uint16_t height = 0;
    int fontId = 0;     // font size moves CSS-em image sizes, and with them the cache dimensions
    int pageCount = 0;  // a rebuilt layout (other settings) changes it
    bool vertical = false;
    bool operator==(const Scope&) const = default;
  };
  struct RedrawKey {
    int spine = -1;
    int page = -1;
    bool vertical = false;
    bool operator==(const RedrawKey&) const = default;
  };
  // cppcheck-suppress-begin uninitMemberVarNoCtor ; references: a Pass without them does not compile
  struct Pass {
    const Job& job;
    const RenderYield& yield;
    int warmedCount = 0;
    bool skippedForHeap = false;
  };
  // cppcheck-suppress-end uninitMemberVarNoCtor

  // The bool steps return false when the run must stop: cancelled, or a page could not be read (heap or
  // SD), so a scan that reached it is not finished and is tried again later. A failed picture does not
  // stop the run; the last one is remembered and not tried again.
  bool warmImage(const ImageBlock& block, Pass& pass);
  bool warmPageImages(const VerticalPage& page, Pass& pass);
  bool warmPageImages(const Page& page, Pass& pass);
  bool warmChapterPage(int page, Pass& pass);
  bool warmRestOfChapter(int pageCount, Pass& pass);
  // Up to `budget` pages of the neighbouring chapter, from its near end.
  void warmAdjacentChapter(int spine, int budget, Pass& pass);
  // Redraws once per page: a cache the render then rejects anyway must not loop render -> warm.
  void redrawAfterDeferredDecode(int page, const Pass& pass);
  // Cache-only decode of a PNG whose decoder does not fit the heap, inside a framebuffer loan.
  ImageBlock::WarmResult warmInFramebuffer(const ImageBlock& block, const Pass& pass);
  bool heapOk() const;

  GfxRenderer& renderer;
  std::atomic<bool> ahead{false};
  // Render task only.
  Scope scope;
  int nextPage = 0;        // first page of that chapter not visited yet
  std::string failedPath;  // the last picture that could not be decoded
  RedrawKey lastRedraw;
};
