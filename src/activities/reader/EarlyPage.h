#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

// The page of a vertical chapter that is shown before the chapter is laid out: whether it must be drawn
// again when the layout ends, and which page it is when it was drawn from an estimated number.
//
// Everything is called with the render lock held, except previewShown() and marksOwed().
class EarlyPage {
 public:
  // --- One load of a chapter

  void beginLoad() {
    previewShown_.store(false, std::memory_order_relaxed);
    realPage_ = NO_PAGE;
    estimatedPage_ = NO_PAGE;
  }

  // Pages are counted from this estimate until reachedRealPage() names the real one.
  void countFrom(const int estimatedPage) { estimatedPage_ = estimatedPage; }

  // The layout found the page that holds the reader's text. Returns how far the pages counted so far are off.
  std::optional<int> reachedRealPage(const int page) {
    realPage_ = page;
    if (estimatedPage_ < 0) return std::nullopt;
    return page - estimatedPage_;
  }

  // --- The preview after a size change: one page laid out alone, ahead of the whole chapter

  void beginPreview() { previewing_ = true; }
  void endPreview(const bool pageDrawn) {
    previewing_ = false;
    previewShown_.store(pageDrawn, std::memory_order_relaxed);
  }
  // True while the screen shows the preview and the layout has not come to a page yet.
  bool previewShown() const { return previewShown_.load(std::memory_order_relaxed); }

  // The page about to be drawn, remembered when it is the preview.
  void notePage(const uint32_t textOffset, const size_t glyphs) {
    if (!previewing_) return;
    previewOffset_ = textOffset;
    previewGlyphs_ = glyphs;
  }

  enum class PreviewMatch : uint8_t { NotThePreview, Same, Differs };
  // The layout came to `page`; after this, previewShown() is false. Same: the screen is already right.
  PreviewMatch takePreview(const int page, const uint32_t textOffset, const size_t glyphs) {
    if (!previewShown_.exchange(false, std::memory_order_relaxed) || page != realPage_) {
      return PreviewMatch::NotThePreview;
    }
    return textOffset == previewOffset_ && glyphs == previewGlyphs_ ? PreviewMatch::Same : PreviewMatch::Differs;
  }

  // --- Drawing it again when the layout ends

  // loanCount: GfxRenderer::frameBufferLoanCount(). A framebuffer lent since then came back white.
  void drawn(const uint32_t loanCount) {
    repaintOwed_ = false;
    loanCount_ = loanCount;
  }
  void oweRepaint() { repaintOwed_ = true; }
  void oweRepaintIfLent(const uint32_t loanCount) {
    if (loanCount != loanCount_) repaintOwed_ = true;
  }
  bool takeRepaint() {
    const bool owed = repaintOwed_;
    repaintOwed_ = false;
    return owed;
  }

  // The kept page may miss a highlight or bookmark mark; looked for once the page rests.
  void oweMarks() { marksOwed_.store(true, std::memory_order_relaxed); }
  bool marksOwed() const { return marksOwed_.load(std::memory_order_relaxed); }
  bool takeMarks() { return marksOwed_.exchange(false, std::memory_order_relaxed); }

 private:
  static constexpr int NO_PAGE = -1;

  int estimatedPage_ = NO_PAGE;
  int realPage_ = NO_PAGE;
  bool previewing_ = false;
  std::atomic<bool> previewShown_{false};
  uint32_t previewOffset_ = 0;
  size_t previewGlyphs_ = 0;
  bool repaintOwed_ = false;
  uint32_t loanCount_ = 0;
  std::atomic<bool> marksOwed_{false};
};
