/**
 * XtcReaderActivity.h
 *
 * XTC ebook reader activity for CrossPoint Reader
 * Displays pre-rendered XTC pages on e-ink display
 */

#pragma once

#include <HalMemory.h>
#include <Xtc.h>

#include <atomic>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "PagedReaderActivity.h"

class XtcReaderActivity final : public PagedReaderActivity {
  std::shared_ptr<Xtc> xtc;

  void launchMenu() override;
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action);

  // Page pixel buffer (a 1-bit page, or plane 1 of a 2-bit page), allocated once and reused for
  // every page turn. Page dimensions are fixed per file, so one buffer serves all pages -- avoids a
  // large malloc/free on every turn (slow) and grabs the block once while the heap is freshest.
  // With PSRAM the buffer lives there and holds a 2-bit page whole, so the gray passes read plane 2
  // from memory instead of streaming it off the card for each one.
  uint8_t* pageBuffer = nullptr;
  size_t pageBufferSize = 0;
  HalMemory::PsramBuffer psramPageBuffer;  // owns pageBuffer when set
  bool ensurePageBuffer(size_t needed);
  bool ensurePsramPageBuffer(size_t needed);
  void freePageBuffer();
  enum class StatusBarOverlayPosition { Bottom, Top };
  struct StatusBarInfo {
    int currentPage;
    int pageCount;
    std::string title;
  };

  void renderPage();
  void renderStatusBarOverlay(StatusBarOverlayPosition position) const;
  StatusBarInfo getStatusBarInfo() const;
  std::vector<manga::TocEntry> chapters() const override;
  void saveProgress() const override;
  void loadProgress() override;
  uint32_t pageCount() const override { return xtc ? xtc->getPageCount() : 0; }
  std::string positionKey() const override { return xtc ? xtc->getPath() : bookPath; }

  bool loadBook() override;
  bool hasBook() const override { return xtc != nullptr; }
  std::string getBookTitle() const override { return xtc ? xtc->getTitle() : ""; }
  std::string getBookAuthor() const override { return xtc ? xtc->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return xtc ? xtc->getThumbBmpPath() : ""; }
  void onReaderEnter() override;
  void onReaderExit() override;
  void readerLoop() override;
  void onReturnFromEndOfBook() override;

  bool orientationLongPressTriggered = false;

 public:
  explicit XtcReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                             bool allowFastInitialRefresh)
      : PagedReaderActivity("XtcReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  void render(RenderLock&&) override;
};
