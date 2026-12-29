#pragma once

#include <BoardConfig.h>

#include <atomic>
#include <memory>
#include <string>

#include "EndOfBookOptions.h"
#include "ReadCharacters.h"
#include "ReaderSessionReporter.h"
#include "ReadingPace.h"
#include "activities/Activity.h"
#include "util/TapZones.h"

class ReaderActivity : public Activity {
  friend class ActivityManager;  // turns pages for a Bluetooth remote (ActivityManager::remoteTurn)

 protected:
  const std::string bookPath;
  int pagesUntilFullRefresh;
  bool forcedRefreshPending = false;

  std::unique_ptr<EndOfBookOptions> endOfBookOptions;
  std::atomic<bool> endOfBookOptionsReady{false};
  ReaderSessionReporter sessionReporter;
  // Time-left speed: fed with forward pages in markPageRendered() (render task), saved with the
  // session. paceFilePath() names the book's cache file; empty for readers that keep none.
  ReadingPace readingPace;
  virtual std::string paceFilePath() const { return {}; }
  std::atomic<bool> paceForwardPending{false};
  uint32_t paceAnchorMs = 0;
  int paceAnchorBp = 0;
  int32_t paceAnchorChars = -1;
  int paceAnchorFile = -1;
  bool paceHasAnchor = false;
  std::atomic<bool> pageRendered{false};
  // Set when a jump unloads the page, cleared by the render that loads the next one. Until then a page turn would jump
  // over the whole chapter.
  std::atomic<bool> chapterChanging{false};
  bool bookRemembered = false;
  void markPageRendered();
  void rememberBookOnceRendered();

  explicit ReaderActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                          std::string bookPath, bool allowFastInitialRefresh);

  virtual bool loadBook() = 0;
  virtual bool hasBook() const = 0;
  virtual std::string getBookTitle() const = 0;
  virtual std::string getBookAuthor() const { return ""; }
  virtual std::string getBookThumbBmpPath() const { return ""; }
  virtual const char* getBookLanguage() const { return nullptr; }
  // A cover thumbnail of this height for the end-of-book ticket, generated if missing. Empty when
  // the format has none, or it could not be made now; the ticket then shows the cat instead.
  virtual std::string prepareEndOfBookCover(int height) { return ""; }
  // False for a reader that draws no book text (manga): the reader font is released while the book
  // is open and restored when it closes or fails to load.
  virtual bool usesReaderFonts() const { return true; }
  void restoreReaderFonts();
  // The file that identifies the book for the reading session's document id.
  virtual std::string sessionDocumentPath() const { return bookPath; }
  virtual void onReaderEnter() = 0;
  virtual void onReaderExit() = 0;
  virtual void readerLoop() = 0;
  // Moves to a whole-book percentage; used for the synced-position prompt.
  virtual void jumpToPercent(int percent) = 0;
  // Writes the position an Insights sync fetched from another device (syncedPosition) as this book's
  // saved progress and drops it. False when there is none.
  virtual bool writeSyncedPosition() { return false; }
  // Where that position falls in this book, in percent; -1 when there is none.
  virtual int syncedPositionPercent() { return -1; }
  // Once per open, after the first page: offers a download the book's hyphenation needs. True when
  // it showed a question.
  virtual bool offerHyphenationPack() { return false; }
  // Called when loadBook() failed. Return true to keep the activity alive
  // (e.g. showing a dialog); false finishes it (the default).
  virtual bool handleLoadFailure() { return false; }
  // Input for whatever handleLoadFailure() left on screen. True while it owns the loop.
  virtual bool handleLoadFailureInput() { return false; }
  // Whole-book progress for the reader.exit plugin event, reusing the
  // per-reader ScreenshotInfo implementations.
  //
  // Upstream added this helper in d3e55c53 with an earlier slice of this
  // feature, then removed it in c1e1fec3 as dead code once no caller remained
  // ("removes unnecessary wrapper structs"). It is reinstated here because this
  // change reintroduces the callers: ReaderActivity.cpp uses it for the progress
  // string and for the session's render-complete basis points, and
  // EpubReaderActivity overrides getProgressBasisPoints() and falls back to it.
  int getProgressPercent() const { return getScreenshotInfo().progressPercent; }
  virtual int getProgressBasisPoints() const { return getProgressPercent() * 100; }
  // False while getProgressBasisPoints() is only a page-count stand-in; the reading speed then
  // takes no sample rather than a skewed one.
  virtual bool hasTextProgress() const { return true; }
  // The page on screen within its file's text. Within one file only: other files' counts may still
  // be estimates that the background count replaces, so a book-wide position can jump between two pages.
  virtual TextPosition textPosition() const { return {}; }

  // Entry points for a Bluetooth remote. Pure, so every book type has to answer for each action: one
  // it does not offer says so in its own class and in the user guide.
  virtual bool pageTurn(bool isForward) = 0;
  // A remote turn is waiting on the render task: cut its background work short, as a key press
  // would. Called from the loop task while the render task may hold the RenderLock.
  virtual void interruptBackgroundWork() {}
  // Next/Previous Chapter on a remote, and a held page key with Chapter Skip.
  virtual bool skipPages(int amount) = 0;
  // Sync Progress, as from the reader menu. False when there is no book to sync.
  virtual bool startProgressSync() = 0;
  // Before a sync or the end of the book; nothing to do in a reader without auto page turn.
  virtual void stopAutoPageTurn() {}
  // False when the book type offers no RemoteShortcut at all.
  virtual bool supportsRemoteShortcuts() const = 0;
  virtual bool remoteShortcut(RemoteShortcut shortcut) = 0;
  virtual bool isAtEndOfBook() const { return false; }
  virtual void onReturnFromEndOfBook() {}
  // A plugin app took over the end-of-book screen. The book is finished: a subclass commits what it does then.
  virtual void onEndOfBookReplaced() {}

  void clearEndOfBookOptionsIfNeeded();
  bool handleBackNavigation();
#if FREEINK_CAP_TOUCH
  // Runs a tapped grid cell's action when it is not a page turn or menu open
  // (those use the regular touch paths). True when the tap was consumed.
  bool handleTapZone(tap_zones::Action action);
  // Per-reader actions; the base handles Back and Refresh.
  virtual bool onTapZoneAction(tap_zones::Action action);
#endif
  /** True while the end-of-book suggestion menu is on screen and owning input. */
  bool endOfBookMenuActive() const;
  /** True while a toolbar, panel or menu over the page owns the device keys: a remote turn is refused. */
  virtual bool inputOverPage() const { return endOfBookMenuActive(); }
  bool handleEndOfBookMenu(bool suppressConfirmRelease = false);
  bool handleEndOfBookPageTurn(bool prevTriggered, bool nextTriggered);
  bool renderEndOfBook(const char* logTag);
  // Sends reader.end once when the end of the book is reached. True when a plugin app replaces the end-of-book screen:
  // the reader is back on the last page and the app opens over it.
  // handoverPages: the pages the turn into the end counts, when an app takes the end over right away.
  bool handleEndOfBookReached(uint32_t handoverPages = 0);
  bool readerEndEmitted = false;
  // For a page turn, before it asks for a redraw: the end-of-book screen is not drawn when an app takes its place.
  // pages: what the turn that got there counts; 0 for a skip.
  bool endOfBookTakenOver(uint32_t pages = 1);
  std::atomic<bool> handingOver{false};  // endOfBookTakenOver() runs: a render queued earlier leaves the end alone
  void disableFastInitialRefresh() { pagesUntilFullRefresh = 0; }
  // pages: how many pages the turn went forward (turns queued during a draw arrive as one call).
  void notePageTurn(bool forward, bool succeeded, uint32_t pages = 1);
  // A Bluetooth remote turn: ActivityManager calls pageTurn() directly, bypassing notePageTurn().
  // skip: a chapter skip, which counts no page.
  void noteRemoteTurn(bool forward, bool skip);
  void flushReaderSession();

 public:
  ~ReaderActivity() override = default;

  static std::unique_ptr<Activity> create(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string path,
                                          bool allowFastInitialRefresh);

  void onEnter() final;
  void onExit() final;
  void loop() final;
  void prepareForSleep() override;

  bool isReaderActivity() const final { return true; }
  ReaderActivity* asReaderActivity() final { return this; }
  bool acceptsRemoteInput() const final { return pageRendered.load(std::memory_order_acquire); }
  bool handleForcedRefresh() final;

 private:
  unsigned long readingSessionStartMs = 0;
  int enterPercent = -1;  // the book's saved progress when it was opened
  // An open counts as a session only once a page was turned or a minute passed (BookStats).
  static constexpr unsigned long SESSION_MIN_MS = 60000;
  unsigned long openedMs = 0;
  std::atomic<bool> pageTurned{false};
  // Read but not in the reading stats yet; flushReadingStats() writes it along with the minutes.
  PendingReading pendingReading;
  ReadCharacters readCharacters;
  std::atomic<uint32_t> forwardPagesPending{0};  // turned forward since the last page reached the screen
  void noteForwardPages(uint32_t pages);
  void countReadCharacters(const TextPosition& at);
  bool sessionCounted = false;
  void countSessionIfEarned(bool byTime);
  bool syncedPositionOffered = false;
  bool hyphenationPackOffered = false;
};
