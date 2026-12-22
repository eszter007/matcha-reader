#pragma once

#include <atomic>
#include <cstdint>

// Which panel of the toolbar menu is open over the page, and what the loop task has asked the render task to do
// about it. The loop task opens, changes and closes panels. Where it does not wait for the render lock, it leaves
// the paint or the close here, and the next render does it.
class ReaderPanelState {
 public:
  enum class Panel : uint8_t { None, Toolbar, Contents, Text, Page, More };
  // PaintFirst: over the bare page, which is kept first. PaintOver: over another panel.
  enum class Owed : uint8_t { None, PaintFirst, PaintOver, Close };

  Panel panel() const { return panel_.load(std::memory_order_relaxed); }
  // Also while a close is owed: the panel may still be on screen.
  bool isOpen() const { return panel() != Panel::None; }
  // Once a close is owed, input goes to the page.
  bool takesInput() const { return isOpen() && !closing_; }
  // For the render task: a panel that is set up and not being closed. Reads `ready_` first (acquire), so that the
  // panel and its setup are seen complete.
  bool drawn() const { return ready_.load(std::memory_order_acquire) && !closing_ && isOpen(); }

  // Loop task. From here to endOpen() nothing is drawn. Cancels an owed close. True when the page on screen is
  // known to be bare: no panel was open, or its close has been rendered.
  bool beginOpen() {
    ready_.store(false, std::memory_order_release);
    // Keeps the setup that follows from moving ahead of the store.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const bool closeRendered = closing_ && takeOwed() != Owed::Close;
    closing_ = false;
    return closeRendered || !isOpen();
  }
  void endOpen() { ready_.store(true, std::memory_order_release); }

  // Loop task. Cancels an owed close: it was for the panel before.
  void show(const Panel panel) {
    panel_.store(panel, std::memory_order_relaxed);
    Owed close = Owed::Close;
    owed_.compare_exchange_strong(close, Owed::None);
    closing_ = false;
  }
  // Loop task, with the render lock held: a render may be drawing the panel.
  void close() { show(Panel::None); }

  // Never replaces a first paint that is still owed: the page must be kept while it is bare.
  void owePaint(const bool first) {
    Owed current = owed_.load();
    while (current != Owed::PaintFirst &&
           !owed_.compare_exchange_weak(current, first ? Owed::PaintFirst : Owed::PaintOver)) {
    }
  }
  // The panel stays open until the loop task sees closeRendered() and calls close().
  void oweClose() {
    pageChanged_ = false;
    closing_ = true;
    owed_ = Owed::Close;
  }
  Owed takeOwed() { return owed_.exchange(Owed::None); }
  // The caller draws the panel or the page itself: an owed paint would repeat it.
  void dropOwed() { owed_ = Owed::None; }
  bool closeRendered() const { return closing_ && owed_.load() != Owed::Close; }

  // Input reached the page while its close was owed: the kept page may no longer be the one to show.
  void noteInput() {
    if (closing_) pageChanged_ = true;
  }
  bool takePageChanged() { return pageChanged_.exchange(false); }

 private:
  std::atomic<Panel> panel_{Panel::None};
  std::atomic<Owed> owed_{Owed::None};
  std::atomic<bool> closing_{false};
  std::atomic<bool> pageChanged_{false};
  std::atomic<bool> ready_{true};
};
