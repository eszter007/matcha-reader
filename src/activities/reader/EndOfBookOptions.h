#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "stats/CharsRead.h"

class GfxRenderer;
struct Rect;
class MappedInputManager;

// Shared End-of-Book screen for the book readers: the finished book as a ticket torn in two -- the
// cover and title on one half with a 読了 stamp, the reading stats on the stub -- and under it a
// Home button beside "Continue with" the next book in the folder (Home alone when there is none).
class EndOfBookOptions {
 public:
  enum class Action { None, Redraw, OpenBook, GoHome, LastPage };

  // Largest cover on the ticket. The thumbnail is made at the height the ticket draws it.
  static constexpr int COVER_HEIGHT = 300;
  // Makes the cover thumbnail at the given height; returns its path, or empty when there is none.
  using CoverFn = std::string (*)(void* ctx, int height);

  explicit EndOfBookOptions(GfxRenderer& renderer);

  // Marks the book finished without the screen, for a plugin app that takes its place. bookLanguage may be null.
  static void recordFinish(const std::string& bookPath, const char* bookLanguage);

  // Loads the stats and finds the next book; no-op when already loaded. Call ONLY from the
  // reader's render() (the render task, serialized by RenderLock) — the loaded flag is the
  // release/acquire publication point that lets the main task read the result safely.
  // Also marks the book finished, so the milestone counts it. bookLanguage may be null;
  // prepareCover may be null when the book type has no cover thumbnail.
  void loadOnce(const std::string& currentBookPath, const std::string& bookTitle, const char* bookLanguage,
                CoverFn prepareCover, void* coverCtx);

  // True when the end screen is showing and should own the reader's input.
  bool menuActive() const;

  // Left/Right and side Up/Down move between Home and Continue, Confirm or a tap activates one,
  // and a short Back press or a previous-page cover key returns to the last page of the book. Fills openPath when the
  // result is OpenBook. Returns Action::None when nothing relevant was pressed; callers continue their normal input
  // path (keeping long-press Back to the file browser working).
  Action handleMenuInput(const MappedInputManager& input, std::string* openPath);

  // Draws the full end screen onto a cleared buffer.
  void render(GfxRenderer& renderer, const MappedInputManager& input);

  // When the only change since the last render is the selection, repaints just the buttons over the
  // frame still in the buffer and returns true; the tilted ticket is not drawn again. Otherwise
  // returns false and the caller does a full render().
  bool repaintSelection(const GfxRenderer& renderer);

 private:
  GfxRenderer& renderer;
  std::string folder;
  std::string title;
  std::string coverPath;
  const uint8_t* stamp_ = nullptr;  // the 読了 / 读完 / 讀完 / 睇完 hanko for the book's language
  // The next book: its file name, and its cover thumbnail path template (empty if none).
  std::string nextName;
  std::string nextCoverTemplate;
  // Snapshot of the stats on the ticket stub, taken once in loadOnce(): the per-book history is
  // loaded, read and dropped there rather than held for the life of the screen.
  struct Summary {
    uint32_t minutes = 0;
    int daysToFinish = 0;  // first reading day to the finish day
    uint32_t lookups = 0;
    uint32_t sentences = 0;
    CharsRead charsRead;  // left at 0 while Show reading speed is off
    uint16_t booksFinished = 0;
    uint16_t languageBooksFinished = 0;
    std::string languageName;  // empty when the book declares no language
    char startedOn[24] = {};   // first reading day, in the stamp's date format; empty when unknown or the same day
    char finishedOn[24] = {};  // the date on the stamp, e.g. "15.10.2026", or "2026.10.15" in Japanese
  };
  Summary summary;
  void loadSummary(const std::string& bookPath, const char* bookLanguage);

  // Draws the ticket halves and the stamp above `bottom`.
  void drawTicket(const Rect& safe, int bottom) const;
  void drawStub(int x, int y, int w, int h) const;
  int stubHeight() const;
  int maxCoverHeight(const Rect& safe, int bottom) const;
  // Height the ticket draws the cover at on this screen.
  int coverHeight() const;
  void drawButtons(int x, int y, int w, int h, int selected) const;

  // 0 = Continue (when there is a next book), the last index = Home.
  int itemCount() const { return nextName.empty() ? 1 : 2; }
  bool isHomeIndex(int index) const { return index == itemCount() - 1; }

  std::atomic<int> selector{0};
  // Set by handleMenuInput when only the selection moved; consumed by repaintSelection().
  std::atomic<bool> selectionMoved{false};
  // Where render() put the button row, and whether a full frame with it is in the buffer.
  int buttonsX = 0, buttonsY = 0, buttonsW = 0;
  bool frameDrawn = false;
  std::atomic<bool> isLoaded{false};

  // Button hit rects in screen coordinates, published by render() for touch input.
  struct HitRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
  };
  mutable HitRect continueRect;
  mutable HitRect homeRect;

  std::string nextPath() const;
};
