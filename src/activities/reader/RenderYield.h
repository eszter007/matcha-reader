#pragma once

#include <atomic>
#include <cstdint>

class MappedInputManager;

// When work on the render task gives way to the reader: a button is down, input arrived since a chosen
// moment, or another render is queued. Input is counted, so it is seen even when its press is over.
// The work holds the render lock, and whoever handles the input waits for that lock: inputArrived()
// comes first. setBuildCancelHook() keeps a pointer to this object, so it lives as long as the reader.
class RenderYield {
 public:
  explicit RenderYield(const MappedInputManager& input) : input(input) {}

  // Any task: any press, and turns that come without one (tilt, automatic).
  void inputArrived() { inputs.fetch_add(1, std::memory_order_relaxed); }
  // How much input arrived so far, for watchFrom() and inputSince().
  uint32_t stamp() const { return inputs.load(std::memory_order_relaxed); }
  bool inputSince(const uint32_t earlier) const { return stamp() != earlier; }

  // The rest is for the render task only.
  void renderStarted() { renderStamp = stamp(); }
  // The moment shouldStop() counts input from. Work behind a page counts from the start of its render: a
  // press made while the page was refreshing came before the work began.
  void watchFrom(const uint32_t earlier) { watchStamp = earlier; }
  void watchFromNow() { watchFrom(stamp()); }
  void watchFromRenderStart() { watchFrom(renderStamp); }
  bool shouldStop() const;
  // shouldStop() of the RenderYield at `self`, for cancel hooks.
  static bool shouldStop(const void* self) { return static_cast<const RenderYield*>(self)->shouldStop(); }

  // True when the next turn has already been requested since the render started.
  //
  // Gate SPECULATIVE tail work on this -- work whose only value is to make the NEXT render
  // faster. It runs on the render task, so it delays the render it is preparing for; when the
  // reader is paging rapidly the page it prepared is skipped past anyway.
  //
  // Do NOT gate work whose absence has a cost of its own. Two that must stay unconditional, both
  // learned the hard way: laying out the next chapter (skipping defers a chapter build into the
  // reader's path, seconds with an Indexing popup) and saving the progress (the record is restored
  // from by the progress-sync path, so a stale one snaps the reader backwards mid-skim).
  bool turnRequested() const;

 private:
  bool stopFor(uint32_t since) const;

  const MappedInputManager& input;
  std::atomic<uint32_t> inputs{0};
  uint32_t renderStamp = 0;
  uint32_t watchStamp = 0;
};
