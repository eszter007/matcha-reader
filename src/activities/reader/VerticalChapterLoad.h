#pragma once

#include <StaticMutex.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

// Where a vertical chapter is between "its layout started" and "the finished chapter is placed", and
// which page the reader is on meanwhile. The layout runs in slices on the render and the loop task.
//
// begin() -> Loading -> stop()             the layout ended inside render()
//                    -> finishBetweenFrames() -> Finished -> takeFinished()
// Loading or Finished -> drop() -> Dropped -> renderStarted()
class VerticalChapterLoad {
 public:
  static constexpr int NO_PAGE = -1;

  // The chapter's pageCount is not final while this holds, so a turn goes to turnForward().
  bool loading() const { return state.load(std::memory_order_relaxed) == State::Loading; }
  // The layout ended between frames and render() has not placed the chapter yet.
  bool finished() const { return state.load(std::memory_order_relaxed) == State::Finished; }
  // The chapter went away before it was placed and no render has started since: a turn names no page.
  bool dropped() const { return state.load(std::memory_order_relaxed) == State::Dropped; }

  // The page on screen, or the one the layout is heading for until it is drawn. NO_PAGE when the
  // final page count decides.
  int page() const { return currentPage.load(std::memory_order_relaxed); }
  // True once that page was drawn by the layout itself.
  bool pageDrawn() const { return drawn.load(std::memory_order_relaxed); }

  void begin(const int targetPage) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    clearPages();
    currentPage.store(targetPage, std::memory_order_relaxed);
    state.store(State::Loading, std::memory_order_relaxed);
  }

  // The layout ended and the caller places the chapter itself; page() stays readable.
  void stop() {
    const std::lock_guard<StaticMutex> guard(turnMutex());  // see whileLoading()
    State expected = State::Loading;
    state.compare_exchange_strong(expected, State::Idle, std::memory_order_relaxed);
  }

  // The layout ended between frames. Returns the page to land on: a forward turn not served yet wins
  // over the page on screen. pendingRequest is the section's own unserved page, NO_PAGE for none.
  int finishBetweenFrames(const int pendingRequest) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    const int requested = turnTarget != NO_PAGE ? turnTarget : pendingRequest;
    turnTarget = NO_PAGE;
    state.store(State::Finished, std::memory_order_relaxed);
    return requested >= 0 ? requested : page();
  }

  // The layout ended inside render(), which places the chapter itself. Returns the page the reader
  // turned to after a page was drawn, NO_PAGE when the saved position still decides.
  int finishInsideRender(const int pendingRequest) {
    const bool turnDecides = pageDrawn() && turned.load(std::memory_order_relaxed);
    const int landing = finishBetweenFrames(pendingRequest);
    takeFinished();
    return turnDecides ? landing : NO_PAGE;
  }

  // True once after finishBetweenFrames().
  bool takeFinished() {
    State expected = State::Finished;
    return state.compare_exchange_strong(expected, State::Idle, std::memory_order_relaxed);
  }

  // The section is gone, and everything noted here was about it.
  void drop() {
    // Nothing to forget, as in every horizontal book.
    if (state.load(std::memory_order_relaxed) == State::Idle && page() == NO_PAGE) return;
    const std::lock_guard<StaticMutex> guard(turnMutex());
    clearPages();
    if (state.load(std::memory_order_relaxed) != State::Idle) state.store(State::Dropped, std::memory_order_relaxed);
  }

  void renderStarted() {
    State expected = State::Dropped;
    state.compare_exchange_strong(expected, State::Idle, std::memory_order_relaxed);
  }

  // A forward turn during the layout. request(page) runs under the same lock as the note, so a page
  // renumbering cannot fall between the two. False when there is no page to count from.
  template <typename Request>
  bool turnForward(Request&& request) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    const int shown = page();
    if (shown < 0) return false;
    turnTarget = shown + 1;
    turned.store(true, std::memory_order_relaxed);
    request(turnTarget);
    return true;
  }

  // Runs use() if a chapter is loading; until it returns, neither stop() nor drop() does. False otherwise.
  template <typename Use>
  bool whileLoading(Use&& use) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    if (!loading()) return false;
    use();
    return true;
  }

  // The layout reached this page and shows it; call before drawing, which takes a second or more, so
  // a press meanwhile asks for the page after it.
  void reachPage(const int index) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    if (!pageDrawn() && turnTarget == NO_PAGE && index != page()) strayPage = index;
    currentPage.store(index, std::memory_order_relaxed);
    if (index >= turnTarget) turnTarget = NO_PAGE;
  }

  // The first page shown was not the one asked for, which did not fit in memory, and the reader has not
  // turned since.
  bool strayedTo(const int index) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    return index >= 0 && index == strayPage;
  }

  void markPageDrawn() { drawn.store(true, std::memory_order_relaxed); }

  // Pages were counted from an estimate; from here they count from the real index. renumber(shift)
  // moves the caller's own pages under the same lock, with shift(page) as the rule.
  template <typename Renumber>
  void shiftPages(const int delta, Renumber&& renumber) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    const auto shift = [delta](const int index) { return index >= 0 ? std::max(0, index + delta) : index; };
    renumber(shift);
    turnTarget = shift(turnTarget);
    currentPage.store(shift(page()), std::memory_order_relaxed);
  }

  // Forgets the page the layout drew. True when it is the one the finished chapter landed on, so the
  // screen is already right.
  bool takeDrawnPage(const int landedPage) {
    const std::lock_guard<StaticMutex> guard(turnMutex());
    const bool same = pageDrawn() && page() == landedPage;
    drawn.store(false, std::memory_order_relaxed);
    currentPage.store(NO_PAGE, std::memory_order_relaxed);
    return same;
  }

 private:
  enum class State : uint8_t { Idle, Loading, Finished, Dropped };

  void clearPages() {
    currentPage.store(NO_PAGE, std::memory_order_relaxed);
    drawn.store(false, std::memory_order_relaxed);
    turnTarget = NO_PAGE;
    strayPage = NO_PAGE;
    turned.store(false, std::memory_order_relaxed);
  }

  std::atomic<State> state{State::Idle};
  std::atomic<int> currentPage{NO_PAGE};
  std::atomic<bool> drawn{false};
  std::atomic<bool> turned{false};  // a forward turn was made during this layout
  int turnTarget = NO_PAGE;         // the page the last unserved forward turn asked for; under turnMutex
  int strayPage = NO_PAGE;          // see strayedTo(); under turnMutex
  // Orders a turn (loop task) against the layout's page (render or loop task). Held for a few stores.
  // Shared: one reader, so one load, at a time.
  static StaticMutex& turnMutex() {
    static StaticMutex mutex;
    return mutex;
  }
};
