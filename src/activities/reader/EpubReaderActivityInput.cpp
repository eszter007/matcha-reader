// The main loop of EpubReaderActivity: buttons, touch, remote, page turns and the actions of the reader menu.

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <DictIndex.h>
#include <HalGPIO.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>

#include "ChapterListActivity.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "EpubReaderActivity.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "EpubReaderUtils.h"
#include "KOReaderCredentialStore.h"
#include "MappedInputManager.h"
#include "QrDisplayActivity.h"
#include "QueuedTurns.h"
#include "ReaderToolbarUi.h"
#include "ReaderUtils.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "activities/settings/ReaderSettingsActivity.h"
#include "components/UITheme.h"
#include "util/FinishedBookFolder.h"
#include "util/HyphenationPacks.h"

void EpubReaderActivity::cancelImageWork() {
  yield_.inputArrived();
  const bool refineWasQueued = imagePage_.cancel();
  // The image's pixel cache (up to 96 KB) was kept for that refine alone. Free it now, or it
  // stays resident under whatever the press opens next -- the reader menu found 7 KB free.
  // Try, never wait: a render still holding the lock frees it on its own way out.
  if (refineWasQueued) {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held()) ImageBlock::releaseRenderCache();
  }
}

void EpubReaderActivity::stepRemote() {
  // The radio stopped for a chapter build: once the render task has let go of the lock, that page
  // is on screen; once stepSectionBuild() has finished the chapter, no parser is left alive and
  // the radio may start again.
  if (radioReleasedForBuild.load()) {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held() && !(section && section->isBuilding())) {
      radioReleasedForBuild = false;
      bleturner::afterPaint();
    }
  }

  // The remote linked, or failed to, after the status bar showed its note: paint the page again.
  {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held() && linkNoteTitle.repaint(bleturner::linkNote())) requestUpdate();
  }
}

// Someone else turned the screen while this reader was stacked (the control
// center's orientation tile). Reflow before the next render, or the page
// would be drawn with a layout built for the previous frame size.
bool EpubReaderActivity::stepOrientation() {
  if (appliedOrientation != SETTINGS.orientation) {
    // Reflow only once the setting has stopped moving. Each reflow repaginates the whole chapter,
    // so rotating through an intermediate orientation used to cost one full rebuild per step --
    // reported in #209 as repeated "Indexing..." for a single shortcut. Deliberately does NOT
    // return while waiting: input must keep being handled, and the reader simply keeps drawing
    // the old layout for the settle window.
    if (pendingOrientation != SETTINGS.orientation) {
      pendingOrientation = SETTINGS.orientation;
      pendingOrientationSinceMs = millis();
    } else if (millis() - pendingOrientationSinceMs >= kOrientationSettleMs) {
      pendingOrientation = 0xFF;
      applyOrientation(SETTINGS.orientation);
      requestUpdate();
      return true;
    }
  } else if (pendingOrientation != 0xFF) {
    // The setting swung back to what is already applied before the window elapsed. Nothing needs
    // reflowing, and a pending value left behind would carry its old timestamp: the next change
    // back to that same orientation would find the settle window already "elapsed" and apply
    // immediately, which is exactly the coalescing this is meant to provide.
    pendingOrientation = 0xFF;
  }
  return false;
}

bool EpubReaderActivity::stepAutoPageTurn(const bool rtlBook) {
  switch (mappedInput.homeButtonAction()) {
    case HomeButtonAction::FileBrowser:
    case HomeButtonAction::ReaderMenu:
    case HomeButtonAction::Bookmark:
    case HomeButtonAction::Sync:
    case HomeButtonAction::Dictionary:
    case HomeButtonAction::Footnotes:
    case HomeButtonAction::CreateClipping:
      autoTurn.stop();
      break;
    default:
      break;
  }

  if (autoTurn.isActive()) {
    if (followTappedLink()) {
      autoTurn.stop();
      requestUpdate();
      return true;
    }
#if FREEINK_CAP_TOUCH
    if (handleTapZone(ReaderUtils::tappedZoneAction(renderer, mappedInput, rtlBook))) return true;
#endif
    const bool touchStopsAutoTurn = ReaderUtils::isTouchMenuGesture(renderer, mappedInput, rtlBook);
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back) || touchStopsAutoTurn) {
      autoTurn.stop();
      if (touchStopsAutoTurn) haptic_feedback::touchAction();
      // updates chapter title space to indicate page turn disabled
      requestUpdate();
      return true;
    }

    if (!chapterSeen()) {
      requestUpdate();
      return true;
    }

    // A page is being drawn: its reading time starts when it is done. Pictures prepared for later pages
    // only use the time left over, and stop when the turn is due.
    if (RenderLock::peek()) {
      if (!imageWarm_.workingAhead()) {
        autoTurn.noteTurn();
      } else if (autoTurn.due()) {
        interruptBackgroundWork();
      }
      return true;
    }

    // A vertical chapter that just finished loading: the queued render takes it over first.
    if (verticalLoad_.finished()) return true;

    if (autoTurn.due()) {
      notePageTurn(true, pageTurn(true));
      return true;
    }
  }

  return false;
}

bool EpubReaderActivity::runBackgroundWork() {
  stepRemote();
  if (stepOrientation()) return true;
  if (stepImageRefine()) return true;
  idleWork_.stepSpxBuild(pageRest(), epub.get(), bookSettings_.isCjk());
  int shown = -1;
  bool shownKnown = false;
  {
    // Never waits: the render task replaces the chapter. A page it is drawing is not at rest.
    RenderLock lock{RenderLock::Try{}};
    shownKnown = lock.held();
    if (shownKnown) shown = shownPage(-1);
  }
  if (shownKnown) {
    idleWork_.stepLookupScan(pageRest(), epub.get(), bookSettings_.isCjk(), currentSpineIndex, shown,
                             {this, &fillLookupScan});
  }
  // Japanese, and Chinese with its converted dictionary, look up through the scan panel instead.
  if (epub && !hideGenericLookup()) idleWork_.stepDictionaryIndexing(pageRest(), bookSettings_.language());
  stepCharCount();
  stepGlyphPrewarm();
  stepPartialExtension();
  stepVerticalBuild();
  // A Text panel change closed during a vertical build is saved once the build ends (see
  // closeOverlayToPage()).
  if (textSettingsDirty && canSaveTextSettings()) saveTextSettingsIfDirty();
  stepSectionBuild();
  stepParkedBuild();
  return false;
}

void EpubReaderActivity::trackFinishedBook(const bool atEndOfBook) {
  // Drop this book from the Recent Books list; if the reader then pages back into the book,
  // re-add it. So removal only sticks if the reader leaves while still on the End-of-Book
  // screen. Acts only on the transition (guarded by recentsEntryRemoved) — no per-frame writes.
  if (SETTINGS.removeReadBooksFromRecents) {
    if (atEndOfBook && !recentsEntryRemoved) {
      // Only treat the book as "removed by us" if it was actually in the list, so the
      // re-add branch below doesn't insert a book the feature never removed.
      recentsEntryRemoved = RECENT_BOOKS.removeByPath(epub->getPath());
    } else if (!atEndOfBook && recentsEntryRemoved) {
      // Re-add (goes to front of the list via addBook — accepted ordering side effect).
      RECENT_BOOKS.addBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath());
      recentsEntryRemoved = false;
    }
  }

  // Arm the move here so ANY exit path (Back, Home, file browser) relocates the book into
  // /Read/ in onExit(); paging back off the end screen disarms it (book not actually
  // finished). If removeReadBooksFromRecents also fired, RecentBooksStore::updatePath in the
  // move path becomes a safe no-op since the entry was already removed.
  if (atEndOfBook) {
    pendingReadFolderMove = SETTINGS.moveFinishedToReadFolder && !finishedbooks::isInside(epub->getPath());
  } else {
    pendingReadFolderMove = false;
  }
}

bool EpubReaderActivity::handleConfirmLongPress() {
  switch (SETTINGS.longPressMenuFunction) {
    case CrossPointSettings::LP_MENU_BOOKMARK:
      if (addBookmark()) bookmarks_.showMessage();
      requestUpdate();
      break;
    case CrossPointSettings::LP_MENU_KOSYNC:
      if (launchKOReaderSync()) {
        return true;
      }
      break;
    case CrossPointSettings::LP_MENU_DICTIONARY:
      openDictionaryWordSelect(/*pageOnScreen=*/true);
      return true;
    case CrossPointSettings::LP_MENU_CREATE_CLIPPING:
      startClipSelection();
      return true;
    case CrossPointSettings::LP_MENU_FOOTNOTES:
      if (places_.hasLink()) {
        restoreSavedPosition();
      } else {
        openFootnoteSelect(false);
      }
      return true;
    case CrossPointSettings::LP_MENU_READER_MENU:
    case CrossPointSettings::LP_MENU_DISABLED:
    default:
      break;
  }
  return false;
}

bool EpubReaderActivity::handleHomeButtonAction() {
  switch (mappedInput.homeButtonAction()) {
    case HomeButtonAction::Bookmark:
      toggleBookmarkWithMessage();
      return true;
    case HomeButtonAction::Sync:
      launchKOReaderSync();
      return true;
    case HomeButtonAction::Dictionary:
      // The page is on screen for a Home-key hold exactly as it is for a Confirm hold, so
      // word selection starts on it rather than re-rendering.
      openDictionaryWordSelect(/*pageOnScreen=*/true);
      return true;
    case HomeButtonAction::CreateClipping:
      startClipSelection();
      return true;
    case HomeButtonAction::ReaderMenu:
      if (usesToolbarMenu() && chapterSeen()) {
        openOverlay(Overlay::Toolbar);
      } else {
        openReaderMenu();
      }
      return true;
    default:
      break;
  }
  return false;
}

bool EpubReaderActivity::handleTouchLongPress(const bool atEndOfBook, const bool tapLooksUp) {
  // A long press on a word looks it up. Deliberately not behind
  // longPressMenuFunction: that setting assigns the *key* hold (Confirm, or the
  // Home key on boards without one), and a press on the glass is a different
  // gesture that means "what is this word". Ahead of the link and menu zones so
  // a hold never reads as the tap those handle. Japanese books go the same way
  // (#278): their own vertical panel opens on the word under the finger, which
  // segments rather than splitting on spaces.
  if (!atEndOfBook && mappedInput.hasTouch()) {
    int pressX = 0;
    int pressY = 0;
    if (mappedInput.wasScreenLongPress(pressX, pressY)) {
      // A long press on highlighted text removes that clipping; anywhere else it looks the word up,
      // or, when a tap already does that, starts a clipping with the finger still down.
      // Buzzed while the finger is still down, so the reader feels when a hold took over from a tap.
      if (onClipping(pressX, pressY)) {
        haptic_feedback::touchAction(/*longPress=*/true);
        startClipSelection(pressX, pressY);
        return true;
      }
      if (tapLooksUp) {
        if (textAtPoint(pressX, pressY)) {
          haptic_feedback::touchAction(/*longPress=*/true);
          startClipSelection(pressX, pressY, pressX, pressY);
        }
      } else {
        haptic_feedback::touchAction(/*longPress=*/true);
        openDictionaryWordSelect(/*pageOnScreen=*/true, pressX, pressY);
      }
      return true;
    }
  }
  return false;
}

bool EpubReaderActivity::followTappedLink() {
  int touchX = 0;
  int touchY = 0;
  if (isAtEndOfBook() || !SETTINGS.touchReaderControls || !mappedInput.hasTouch() ||
      !mappedInput.wasScreenTapped(touchX, touchY)) {
    return false;
  }
  char href[FOOTNOTE_HREF_LEN];
  bool note = false;
  if (!pageLinks_.hrefAt(touchX, touchY, href, note)) return false;
  haptic_feedback::touchAction();
  // Without memory for the panel, the tap goes to the note.
  if (!note || !openFootnotesPanel(href)) navigateToHref(href, true);
  return true;
}

bool EpubReaderActivity::handlePageTap(const bool atEndOfBook, const bool tapLooksUp, const bool rtlBook,
                                       bool& tapUnanswered) {
  // Link taps take priority over every tap zone.
  if (followTappedLink()) return true;

  const auto zone = ReaderUtils::tappedZoneAction(renderer, mappedInput, rtlBook);
#if FREEINK_CAP_TOUCH
  if (handleTapZone(zone)) return true;
#endif

  // A tap on a word looks it up, ahead of a Reader Menu cell; a tap on empty space there still opens the menu.
  // In such a cell a near miss still means the word: a full line around text, not half, so only
  // clearly empty space opens the menu.
  // A tap the page could not answer for in time may have been on a word, so it does not open the
  // menu. A lookup is not opened either: it would wait for the render lock through a chapter build.
  if (!atEndOfBook && tapLooksUp) {
    int tapX = 0;
    int tapY = 0;
    if (mappedInput.wasScreenTapped(tapX, tapY) &&
        textAtPoint(tapX, tapY, zone == tap_zones::Action::Menu ? 2 : 1, &tapUnanswered)) {
      openDictionaryWordSelect(/*pageOnScreen=*/true, tapX, tapY);
      return true;
    }
  }
  return false;
}

#if FREEINK_CAP_TOUCH
bool EpubReaderActivity::onTapZoneAction(const tap_zones::Action action) {
  using Action = tap_zones::Action;
  // A refresh leaves the reading as it is; every other action ends automatic turning and queued turns.
  if (action != Action::FullRefresh) {
    if (!chapterSeen() && action != Action::Back) return false;
    if (autoTurn.isActive()) {
      autoTurn.stop();
      requestUpdate();
    }
    pendingManualTurn = 0;
  }
  switch (action) {
    case Action::Back:
      if (!places_.hasLink()) break;
      restoreSavedPosition();
      return true;
    case Action::Bookmarks:
      openBookmarks(/*reopenMenuOnCancel=*/false);
      return true;
    case Action::FontSettings:
      openTextSettings(/*returnToPanel=*/false);
      return true;
    case Action::ToggleBookmark:
      toggleBookmarkWithMessage();
      return true;
    default:
      break;
  }
  return ReaderActivity::onTapZoneAction(action);
}
#endif

void EpubReaderActivity::openBookmarks(const bool reopenMenuOnCancel) {
  updateBookTotals(lastViewportWidth, lastViewportHeight);
  startActivityForResult(makeUniqueNoThrow<EpubReaderBookmarksActivity>(renderer, mappedInput, epub, epub->getPath(),
                                                                        /*scrubOnEnter=*/shownPageHasImages_,
                                                                        BookmarkPercentFn{this, &bookmarkPercent}),
                         [this, reopenMenuOnCancel](const ActivityResult& result) {
                           loadCachedBookmarks();
                           if (!result.isCancelled) {
                             applyProgressChange(std::get<ProgressChangeResult>(result.data));
                           } else if (reopenMenuOnCancel) {
                             openReaderMenu();
                           } else {
                             requestUpdate();
                           }
                         });
}

void EpubReaderActivity::handleMenuRequest(const bool touchMenu) {
  if (touchMenu && !ignoreNextConfirmRelease) haptic_feedback::touchAction();
  if (ignoreNextConfirmRelease) {
    // Entered the reader with Confirm still held (opened from the file browser); the
    // release ending that press must not also open the menu.
    ignoreNextConfirmRelease = false;
  } else if (usesToolbarMenu() && chapterSeen()) {
    // Toolbar style: the page is on screen and in the framebuffer, so paint the
    // toolbar over it (one refresh) instead of pushing a full-screen menu.
    pendingManualTurn = 0;
    openOverlay(Overlay::Toolbar);
  } else {
    openReaderMenu();
  }
}

bool EpubReaderActivity::handleShortcutButtons(const bool endOfBookMenuOpen) {
  // The end-of-book menu owns every button while it is up.
  if (endOfBookMenuOpen) return false;

  if (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::CREATE_CLIPPING && mappedInput.wasPowerSingleClick() &&
      !mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    startClipSelection();
    return true;
  }

  if (mappedInput.sideActionFired(CrossPointSettings::SIDE_BTN_CREATE_CLIPPING)) {
    startClipSelection();
    return true;
  }

  // Handle short power button press for footnotes
  if (mappedInput.homeButtonAction() == HomeButtonAction::Footnotes ||
      (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::FOOTNOTES && mappedInput.wasPowerSingleClick() &&
       !gpio.wasReleased(HalGPIO::BTN_DOWN)) ||
      mappedInput.sideActionFired(CrossPointSettings::SIDE_BTN_FOOTNOTES)) {
    toggleFootnotes();
    return true;
  }

  return false;
}

void EpubReaderActivity::playQueuedTurns(const bool buildServingTurns) {
  if (!chapterSeen()) {
    // The chapter was dropped after the latch (re-layout, build failure,
    // bookmark jump): the queued turn no longer names a page.
    pendingManualTurn = 0;
    return;
  }
  const bool forward = pendingManualTurn > 0;
  int queued = forward ? pendingManualTurn : -pendingManualTurn;
  pendingManualTurn = 0;
  // Presses queued while the panel was busy collapse into one refresh: the lock keeps the render
  // task off until the last turn, and pageTurn() takes it nested. A run stops at a chapter edge;
  // the rest of it is dropped. In a chapter still being laid out, turns past its first unbuilt
  // page wait for the render that builds it.
  // A vertical build holds the lock for its whole run, so a turn it serves takes one press.
  uint32_t turned = 0;
  if (buildServingTurns) {
    if (pageTurn(forward)) turned = 1;
  } else {
    RenderLock lock(*this);
    if (!chapter()) {  // dropped while this waited: a turn would take that for the end of the chapter
      requestUpdate();
      return;
    }
    int held = 0;
    if (forward && section) {
      const auto turns = splitQueuedForwardTurns(queued, section->mayHaveMorePages(), section->currentPage,
                                                 static_cast<int>(section->pageCount));
      queued = turns.now;
      held = turns.held;
    }
    const int startSpine = currentSpineIndex;
    while (queued > 0 && pageTurn(forward)) {
      ++turned;
      --queued;
      if (currentSpineIndex != startSpine) break;
    }
    if (turned > 0 && queued == 0 && currentSpineIndex == startSpine) pendingManualTurn = static_cast<int8_t>(held);
  }
  notePageTurn(forward, turned > 0, turned);
  if (turned > 0 && pendingManualTurnTouch) haptic_feedback::touchAction();
  // Held turns keep the flag, so their replay buzzes too.
  if (pendingManualTurn == 0) pendingManualTurnTouch = false;
}

void EpubReaderActivity::handlePageTurn(const ReaderUtils::TouchPageTurn& touch, const bool turnGuardActive) {
  auto [prevTriggered, nextTriggered, fromTilt] = ReaderUtils::detectPageTurn(mappedInput, useReversedPageTurn());
  prevTriggered = prevTriggered || touch.prev;
  nextTriggered = nextTriggered || touch.next;
  if (!prevTriggered && !nextTriggered) {
    return;
  }

  // At end of the book with no suggestion menu, forward button goes home and back
  // button returns to last page
  if (handleEndOfBookPageTurn(prevTriggered, nextTriggered)) return;

  if (gpio.wasReleased(HalGPIO::BTN_POWER) && gpio.wasReleased(HalGPIO::BTN_DOWN)) {
    return;
  }

  const unsigned long heldMs = (touch.prev || touch.next) ? touch.heldMs : mappedInput.getHeldTime();
  const bool longPress = !fromTilt && heldMs >= ReaderUtils::SKIP_HOLD_MS;
  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.CHAPTER_SKIP) {
    const bool moved = skipPages(prevTriggered ? -1 : 1);
    // A skip is navigation, not reading: it never counts toward session dwell.
    notePageTurn(false, moved);
    if (moved && (touch.prev || touch.next)) haptic_feedback::touchAction(true);
    return;
  }

  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.ORIENTATION_CHANGE) {
    const uint8_t newOrientation =
        nextTriggered ? (SETTINGS.orientation - 1 + SETTINGS.ORIENTATION_COUNT) % SETTINGS.ORIENTATION_COUNT
                      : (SETTINGS.orientation + 1) % SETTINGS.ORIENTATION_COUNT;
    applyOrientation(newOrientation);
    if (touch.prev || touch.next) haptic_feedback::touchAction(true);
    requestUpdate();
    return;
  }

  // No current section, attempt to rerender the book
  if (!chapterSeen()) {
    {
      RenderLock lock{RenderLock::Try{}};  // not held: the chapter is loading now, and this is no new try
      if (lock.held()) forgetLoadFailure();
    }
    requestUpdate();
    return;
  }

  // Refuse to START a turn while a render is in flight, OR within a short window
  // of the last turn. render() runs on its own task (renderTaskLoop) concurrently
  // with input; a slow AA/image page display lags behind fast taps, and a second
  // turn firing before the first commits its differential baseline writes the
  // panel twice -> two overlapping page segments. RenderLock::peek() catches a
  // render that has already taken the lock (mirrors the automatic-turn guard),
  // but there is a brief window between requesting a turn and the render task
  // acquiring the lock where peek() is still false — a mashed second tap slips
  // through there, which is what still triggered after slow image pages. The
  // gap since the last turn bridges that startup latency; after it, peek() takes
  // over for the rest of the (variable-length) render. The press is latched, not
  // dropped: playQueuedTurns() runs it on the first idle tick, so one
  // eager tap during a slow render still turns the page. Up to four presses
  // either way are counted and applied together.
  if (turnGuardActive) {
    pendingManualTurn = queueTurn(pendingManualTurn, !prevTriggered);
    pendingManualTurnTouch = touch.prev || touch.next;
    return;
  }

  const bool succeeded = pageTurn(!prevTriggered);
  notePageTurn(!prevTriggered, succeeded);
  if (succeeded && (touch.prev || touch.next)) haptic_feedback::touchAction();
}

void EpubReaderActivity::readerLoop() {
  if (panelPageReady.exchange(false, std::memory_order_acquire)) {
    const auto panel = panelAfterRender.exchange(PanelAfterRender::None, std::memory_order_relaxed);
    if (panel == PanelAfterRender::Footnotes) openFootnotesPanel();
    if (panel == PanelAfterRender::Translation) openTranslationPanel();
    return;
  }
  // Cancel any in-flight background image warm the moment the user touches a button -- BEFORE
  // any handler below can request a render, push a subactivity, or pop this activity (push/pop
  // block on the RenderLock the warm's render() call is still holding; the warm polls this
  // stamp per decode block, so the wait stays in the milliseconds).
  if (mappedInput.wasAnyPressed()) cancelImageWork();
  if (runBackgroundWork()) return;

  // End-of-Book screen reached (currentSpineIndex == spine count) means the book is
  // finished. Two independent finished-book features key off this same condition.
  const bool atEndOfBook = currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount();

  clearEndOfBookOptionsIfNeeded();

  if (currentSpineIndex < epub->getSpineItemsCount() - 1) bookFinished = false;
  trackFinishedBook(atEndOfBook || bookFinished);

  const bool rtlBook = ReaderUtils::isRtlBookLanguage(epub->getLanguage());
  const auto touch = ReaderUtils::detectTouchPageTurn(renderer, mappedInput, rtlBook, useReversedPageTurn());

  if (bookmarks_.expireMessage(ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS)) requestUpdate();

  if (showFontDamagedMessage && (millis() - fontDamagedMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showFontDamagedMessage = false;
    requestUpdate();
  }

  // The toolbar reader menu owns all input while shown, ahead of the automatic page turn
  // below: the More panel's rate popup switches automatic turning on and leaves the panel
  // open, so the timer must neither flip the page under it nor eat the panel's next
  // Confirm/Back release.
  applyPendingOverlayClose();
  // Input while a close is owed goes to the page; a page it turns must be rendered, not the snapshot.
  if (mappedInput.wasAnyPressed() || mappedInput.wasAnyReleased()) panel_.noteInput();
  if (panel_.takesInput()) {
    if (usesToolbarMenu()) {
      // Hold the interval at zero elapsed so closing the panel starts a fresh one.
      autoTurn.noteTurn();
      handleOverlayInput();
      return;
    }
    // The style was switched off while an overlay was up (Settings reached via
    // the More panel); fall back to the clean page.
    {
      RenderLock lock;  // the render task may be inside renderOverlay()
      panel_.close();
      toolbarUi.reset();
    }
    discardOverlayPage();
    requestUpdate();
    return;
  }

  if (stepAutoPageTurn(rtlBook)) return;

  if (clippings_.expireMessage(ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS)) requestUpdate();

  // While the end-of-book suggestion menu is up it owns Confirm/Back/navigation, so it
  // gets this tick's input first and the long-press shortcuts below stay inert behind it
  // -- a hold there must not drop a bookmark onto the suggestion screen or paint the
  // dictionary word picker over it. Anything the menu does not handle (long-press Back to
  // the file browser, say) still falls through to the regular handlers.
  if (handleEndOfBookMenu()) {
    return;
  }
  const bool endOfBookMenuOpen = endOfBookMenuActive();

  const unsigned long confirmHoldMs = confirmLongPressThreshold();
  // wasLongPressed() suppresses the release that follows it, so leave it unpolled while
  // the end-of-book menu owns Confirm -- otherwise the menu never sees that release.
  const bool confirmLongPressed = !endOfBookMenuOpen && confirmHoldMs != 0 &&
                                  mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, confirmHoldMs);
  const bool confirmReleased = mappedInput.wasReleased(MappedInputManager::Button::Confirm);
  if (confirmLongPressed && handleConfirmLongPress()) return;
  if (!endOfBookMenuOpen && handleHomeButtonAction()) return;

  const bool tapLooksUp = ReaderUtils::tapLooksUp(mappedInput);
  if (handleTouchLongPress(atEndOfBook, tapLooksUp)) return;

  bool tapUnanswered = false;
  if (handlePageTap(atEndOfBook, tapLooksUp, rtlBook, tapUnanswered)) return;

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Two-finger pinch steps the font size: spread apart = larger, pinch in = smaller.
  float pinchScale = 1.0f;
  if (!atEndOfBook && SETTINGS.touchReaderControls && BoardConfig::isMetalioEInk4Plus() &&
      mappedInput.wasPinch(pinchScale)) {
    stepFontSize(pinchScale > 1.0f ? 1 : -1);
    return;
  }
#endif

  const bool touchMenu = !tapUnanswered && ReaderUtils::isTouchMenuGesture(renderer, mappedInput, rtlBook);
  if (confirmReleased || touchMenu) {
    handleMenuRequest(touchMenu);
    return;  // no build step before the menu shows
  }

  // Short press Back restores position when viewing a footnote (takes priority over navigation)
  if (places_.hasLink() && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_BACK_OR_HOME_MS) {
    restoreSavedPosition();
    return;
  }

  if (handleBackNavigation()) return;

  if (handleShortcutButtons(endOfBookMenuOpen)) return;

  // Manual turns can't outrun the panel, so handlePageTurn() refuses to start a
  // turn while a render is in flight or inside a short post-turn gap. But the
  // press itself shouldn't be lost: it's latched into pendingManualTurn and
  // playQueuedTurns() runs it on the first idle tick after the guard clears.
  constexpr unsigned long kMinManualTurnGapMs = 200;
  // A vertical chapter build holds the RenderLock for its whole duration (seconds), so the guard
  // below would latch every press for that entire window and replay it only once the build ends.
  // That shadowed the build's own mid-build page-request path -- reachable in principle from
  // pageTurn(), but unreachable in practice for a button press, which is the only way a reader
  // turns a page. Let presses through while a build runs; pageTurn() routes them to the build,
  // which serves each page as it is laid out.
  const bool buildServingTurns = verticalLoad_.loading();
  const bool turnGuardActive =
      !buildServingTurns && (RenderLock::peek() || autoTurn.msSinceTurn() < kMinManualTurnGapMs);
  if (dropQueuedTurns_.exchange(false, std::memory_order_relaxed)) pendingManualTurn = 0;
  if (pendingManualTurn != 0 && !turnGuardActive) {
    playQueuedTurns(buildServingTurns);
    return;
  }

  // Handle short power button press for word lookup
  if (mappedInput.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::WORD_LOOKUP) ||
      ReaderUtils::wordLookupSideToggle(mappedInput)) {
    openDictionaryWordSelect(/*pageOnScreen=*/true);
    return;
  }

  handlePageTurn(touch, turnGuardActive);
}

void EpubReaderActivity::openReaderMenu() {
  requestVerticalBuildNotice();
  pendingManualTurn = 0;
  if (usesToolbarMenu()) {
    // Reached from a child activity's result handler (footnotes, bookmarks,
    // go-to-percent... cancelled back to the menu), so the framebuffer holds
    // that screen, not the page: re-render the page and let renderBook() put
    // the toolbar on top. The in-reader fast path is openOverlay().
    // Build the toolbar before committing to it: a low heap here is routine (the
    // first visit to a page with an image has just spent tens of KB extracting and
    // decoding it), and leaving the panel open with no toolbar would draw nothing.
    if (!toolbarUi) {
      toolbarUi = makeUniqueNoThrow<ReaderToolbarUi>(renderer);
      if (!toolbarUi) {
        LOG_ERR("ERS", "OOM: reader toolbar, staying on the page");
        return;
      }
    }
    cursor_.reopenToolbar(!mappedInput.hasTouch());
    toolbarUi->begin();
    panel_.show(Overlay::Toolbar);  // last: from here on a render draws it
    discardOverlayPage();
    requestUpdate();
    return;
  }
  // The render task replaces and builds the chapter, and reads the page totals.
  RenderLock lock;
  const auto span = sectionPageSpan();
  const int sectionPage = span.page;
  const int sectionPageCount = span.count;
  // The menu header shows the same ToC-chapter-wide numbering and page-based book
  // progress as the status bar.
  updateBookTotals(lastViewportWidth, lastViewportHeight);
  float bookProgress = 0.0f;
  if (bookTotals_.known()) {
    bookProgress = bookTotals_.bookPercent(sectionPage);
  } else if (epub->getBookSize() > 0 && chapter() && sectionPageCount > 0) {
    const float chapterProgress = static_cast<float>(sectionPage - 1) / static_cast<float>(sectionPageCount);
    bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f;
  }
  const int currentPage = bookTotals_.chapterPage(sectionPage);
  const int totalPages = bookTotals_.chapterPages(sectionPage);
  const int bookProgressPercent = EpubReaderUtils::shownBookPercent(bookProgress);
  // Word Lookup follows the text's language, not its layout direction: a Japanese book read
  // horizontally keeps it, and so does a book with no CJK language that has vertical text forced on.
  const bool isCjkContent = bookSettings_.mayBeVertical();
  const bool hasWordLookup = isCjkContent && chapter() && DictIndex::isAvailable();
  const bool hasPageText = !currentPageText().empty();
  const bool hasFootnotes = refreshSectionFootnotesIfBuilt();
  lock.unlock();
  char jumpBackTarget[8];
  places_.formatJumpBackTarget(jumpBackTarget, sizeof(jumpBackTarget));
  startActivityForResult(
      makeUniqueNoThrow<EpubReaderMenuActivity>(
          renderer, mappedInput, epub->getTitle(), currentPage, totalPages, bookProgressPercent, SETTINGS.orientation,
          hasFootnotes, !bookmarks_.empty(), hasWordLookup, useVerticalText(), useFurigana(), hasPageText,
          /*imageReaderMinimal=*/false, /*mangaMode=*/false,
          /*hideGenericLookup=*/hideGenericLookup(), /*showPanelsOnlyToggle=*/false, /*panelsOnlyEnabled=*/false,
          /*scrubOnEnter=*/shownPageHasImages_, CLIPPINGS.hasClippings(),
          places_.hasJumpOrigin() ? jumpBackTarget : nullptr, places_.recentPageLabels(epub.get())),
      [this](const ActivityResult& result) {
        const auto& menu = std::get<MenuResult>(result.data);
        applyOrientation(menu.orientation);
        toggleAutoPageTurn(menu.pageTurnOption);
        applyLanguageOverride(menu.languageOverride);
        applyVerticalFuriganaOverride(menu.verticalOverride, menu.furiganaOverride);
        if (!result.isCancelled) {
          pendingRecentPageIndex = menu.recentPageIndex;
          onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
        }
        requestUpdate();
      });
}

void EpubReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  // Menu-launched sub-screens return one level to the reader menu when
  // cancelled (Back button or back gesture, identical on touch and button
  // devices), instead of dropping to the reading surface. Home-gesture exits
  // never run these handlers (ActivityManager replaces the stack), so they
  // cannot re-open the menu.
  switch (action) {
    case EpubReaderMenuActivity::MenuAction::READER_SETTINGS: {
      // Free the layout before the settings screens allocate; the next render reloads or rebuilds
      // it. Toolbar style only: the list menu reopens before that render and needs the section.
      if (usesToolbarMenu()) dropSectionsKeepingPosition();
      // Push settings opened on the Reader tab; Back pops straight back into the book. Font or
      // margin changes are picked up on return: the SD font system reloads to the new selection
      // and the next render's section-cache parameter check rebuilds the layout if needed.
      // Book Language comes back in a MenuResult, read via get_if since ReaderSettingsActivity
      // sets none when it showed no such row.
      auto readerSettings = makeUniqueNoThrow<ReaderSettingsActivity>(
          renderer, mappedInput, /*initialCategory=*/1,
          /*finishOnBack=*/true, bookSettings_.script(), bookSettings_.language(),
          /*mangaMode=*/false,
          /*hideMangaOnlySettings=*/true, StrId::STR_NONE_OPT, static_cast<int8_t>(bookSettings_.ownLanguage()));
      if (!readerSettings) {
        showLowMemory();
        break;
      }
      readerSettings->setBookTextProfile(bookSettings_.textProfile());
      readerSettings->setBookLayout(useVerticalText(), epub->pageProgressionRtl());
      readerSettings->setHyphenationPack(hyphpacks::packFor(epub->getLanguage()), epub->getPath());
      readerSettings->setBookFontOffered(bookHasFonts_);
      bookSettings_.rememberTextProfile();
      startActivityForResult(std::move(readerSettings), [this](const ActivityResult& result) {
        // Before Book Language, which can switch the book to another script and profile.
        followTextProfileChanges();
        if (const auto* menu = std::get_if<MenuResult>(&result.data)) {
          applyLanguageOverride(menu->languageOverride);
        }
        // A Tategaki/Zhipai change applies to the open book unless it has its own choice.
        if (chapterSeen() && useVerticalText() != verticalChapterSeen()) {
          dropSectionsKeepingPosition();
        }
        sdFontSystem.ensureLoaded(renderer);
        sdFontSystem.setCjkFallbackNeeded(renderer, bookSettings_.fontScript());
        syncBookFonts();
        // Reading Orientation now only changes via this screen (removed from the reader's
        // own quick menu, which used to apply it straight from the popup via
        // applyOrientation(menu.orientation)): pick up a change the same way onEnter()
        // does, or it would silently wait for the book's next full open to take effect.
        ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
        // Return to the reader MENU (where the user came from), not the page. The list menu
        // is built before the next render and reads the section, so after a switch from the
        // toolbar style dropped it, go back to the page instead.
        if (!usesToolbarMenu() && !chapterSeen()) {
          requestUpdate();
          return;
        }
        openReaderMenu();
      });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER: {
      const int tocIdx = currentTocIndex();
      // Release the section while the chapter list is up (mirrors the
      // TEXT_SETTINGS path): picking a chapter resets it anyway, and its
      // tens-of-KB footprint is the difference between the chapter list
      // holding its CJK glyph arena (RAM-only repaints) and re-reading
      // glyphs from SD on every row step. Cancel restores via the same
      // cached-position rebuild TEXT_SETTINGS uses.
      // A vertical chapter stays: one still loading would have to start again.
      {
        RenderLock lock;
        if (section) dropSectionsKeepingPosition();
      }
      auto chapters = makeUniqueNoThrow<EpubChapterSource>(epub, tocIdx);
      startActivityForResult(
          chapters ? makeUniqueNoThrow<ChapterListActivity>(renderer, mappedInput, std::move(chapters)) : nullptr,
          [this](const ActivityResult& result) {
            if (result.isCancelled) {
              openReaderMenu();
              return;
            }
            const auto& chapterResult = std::get<ChapterResult>(result.data);
            rememberJumpOrigin();
            RenderLock lock(*this);

            moveTo(chapterResult.spineIndex, PlaceToOpen::atLink(chapterResult.anchor));
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::FOOTNOTES: {
      // The menu is still in the framebuffer; the panel floats over the page, so it opens once
      // render() has put the page back.
      openPanelAfterRender(PanelAfterRender::Footnotes);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BLUETOOTH:
    case EpubReaderMenuActivity::MenuAction::NIGHT_MODE:
      // Handled in-place by EpubReaderMenuActivity so its On/Off value updates
      // without closing the menu.
      break;
    case EpubReaderMenuActivity::MenuAction::FRONTLIGHT:
      // Handled in-place by EpubReaderMenuActivity using the live frontlight HAL.
      break;
    case EpubReaderMenuActivity::MenuAction::GO_TO_PERCENT: {
      ChapterPosition position;
      {
        RenderLock lock(*this);  // the render task replaces the chapter
        position = chapterPosition();
      }
      const int initialPercent = bookPercentFor(position);
      startActivityForResult(
          makeUniqueNoThrow<EpubReaderPercentSelectionActivity>(renderer, mappedInput, initialPercent,
                                                                /*scrubOnEnter=*/shownPageHasImages_),
          [this](const ActivityResult& result) {
            if (result.isCancelled) {
              openReaderMenu();
            } else {
              jumpToPercent(std::get<PercentResult>(result.data).percent);
            }
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DICTIONARY: {
      // The menu was the last thing drawn, so the panel has to paint the page itself.
      openDictionaryWordSelect(/*pageOnScreen=*/false);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DISPLAY_QR: {
      const std::string pageText = currentPageText();
      if (!pageText.empty()) {
        startActivityForResult(makeUniqueNoThrow<QrDisplayActivity>(renderer, mappedInput, pageText),
                               [this](const ActivityResult& result) {});
        break;
      }
      // If no text (e.g. an image-only page) or page loading failed, just close menu
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_HOME: {
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      {
        RenderLock lock(*this);
        if (epub && chapter()) {
          // The progress file lives in the cache being cleared, so it is written afterwards; its
          // content offset is read first, while the chapter is still loaded, so the book reopens on
          // the same text however the rebuilt cache lays it out.
          const int spine = currentSpineIndex;
          const int page = shownPage(0);
          const int total = chapterPageTotal(0);
          const auto offset = visibleOffsetForPage(page);
          const auto percent = static_cast<uint8_t>(pageBasedPercent(spine, page + 1));
          section.reset();
          dropVerticalSection();
          epub->clearCache();
          epub->setupCacheDir();
          if (!EpubReaderUtils::saveProgress(*epub, spine, page, total, bookSettings_.verticalByte(),
                                             bookSettings_.furiganaByte(), percent, offset)) {
            LOG_ERR("ERS", "Failed to save progress before cache clear");
          }
        }
      }
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::SCREENSHOT: {
      {
        RenderLock lock(*this);
        pendingScreenshot = true;
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SYNC: {
      launchKOReaderSync();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BOOKMARKS: {
      openBookmarks(/*reopenMenuOnCancel=*/true);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::WORD_LOOKUP: {
      openWordLookupPanel(/*pageOnScreen=*/false);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TRANSLATE_PAGE: {
      openPanelAfterRender(PanelAfterRender::Translation);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TOGGLE_VERTICAL:
    case EpubReaderMenuActivity::MenuAction::TOGGLE_FURIGANA:
      break;
    case EpubReaderMenuActivity::MenuAction::SAVE_CLIPPING: {
      startClipSelection();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::VIEW_CLIPPINGS: {
      openClippings();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TOGGLE_BOOKMARK: {
      // A short message confirms the change.
      if (addBookmark()) bookmarks_.showMessage();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::JUMP_BACK: {
      jumpBack();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::RECENT_PAGES: {
      goToRecentPage(pendingRecentPageIndex);
      pendingRecentPageIndex = -1;
      break;
    }
  }
}

unsigned long EpubReaderActivity::confirmLongPressThreshold() const {
  // The setting is hidden on these boards, so a stale stored value must not act.
  if (BoardConfig::hasTouch()) return 0;
  switch (SETTINGS.longPressMenuFunction) {
    case CrossPointSettings::LP_MENU_BOOKMARK:
    case CrossPointSettings::LP_MENU_DICTIONARY:
    case CrossPointSettings::LP_MENU_CREATE_CLIPPING:
    case CrossPointSettings::LP_MENU_FOOTNOTES:
      return ReaderUtils::BOOKMARK_HOLD_MS;
    case CrossPointSettings::LP_MENU_KOSYNC:
      return KOREADER_STORE.hasCredentials() ? ReaderUtils::GO_HOME_MS : 0;
    case CrossPointSettings::LP_MENU_READER_MENU:
    case CrossPointSettings::LP_MENU_DISABLED:
    default:
      return 0;
  }
}

void EpubReaderActivity::toggleAutoPageTurn(const uint8_t selectedPageTurnOption) {
  if (!autoTurn.select(selectedPageTurnOption)) return;

  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  // resets cached section so that space is reserved for auto page turn indicator when None or progress bar only
  if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
    dropSectionsKeepingPosition();
  }
}

// The turn while a vertical chapter loads. With or without the render lock: it only leaves requests the
// build polls.
bool EpubReaderActivity::turnWhileLoading(const bool isForwardTurn) {
  autoTurn.noteTurn();
  if (!isForwardTurn) {
    // Backward needs a page already written, which means a cache read-back the build's own
    // working set cannot fund. Say so instead of ignoring the press.
    withLoadingChapter([this](VerticalSection& loading) {
      if (verticalLoad_.page() >= 0) loading.requestBuildNotice();
    });
    return false;
  }
  // Served by the build itself, the moment the page is laid out (the next slice reads it back
  // if it already is). Not drawn by render() between slices: a full page render's glyph and
  // font working set next to the build's own ran the heap out mid-build (device log: OOM on
  // the page index after three turns).
  // verticalLoad_ keeps the page too: one behind the build's frontier is served by a read-back
  // that a tight heap refuses. tickVerticalBuild() lands on it at the end.
  // turnForward() finds no page once the chapter is dropped, and dropVerticalSection() waits for it.
  return verticalLoad_.turnForward([this](const int page) NO_LOCK_CHECK {
    if (verticalSection) verticalSection->requestPageDuringBuild(page);
  });
}

bool EpubReaderActivity::pageTurn(bool isForwardTurn) {
  // A "Bluetooth failed" note has been read: the page this turn paints shows the title again.
  bleturner::acknowledgeLinkNote();

  lastTurnForward_.store(isForwardTurn, std::memory_order_relaxed);

  // A vertical chapter is still being laid out: pageCount counts only the pages so far, so the normal path
  // below would take the last of them for the end of the chapter. The turn goes to the build's page request
  // instead, and the page shows as soon as it exists.
  //
  // Ahead of the RenderLock below: the render task holds it until the reader's page is up, which can take
  // seconds, and this only leaves a request that the build polls.
  if (verticalLoad_.loading()) return turnWhileLoading(isForwardTurn);
  // The chapter was dropped while it loaded and is not drawn again yet. A remote's turn still arrives
  // here and would skip a chapter.
  if (verticalLoad_.dropped()) {
    requestUpdate();
    return false;
  }

  // Tilt- and auto-page-turn calls reach here without a button press, so the loop()-side stamp
  // bump didn't fire -- cancel a running image warm before blocking on the RenderLock it holds.
  yield_.inputArrived();
  imagePage_.cancel();
  // The render task draws, replaces and drops the chapter.
  const bool hadChapter = chapterSeen();
  RenderLock lock(*this);
  // It may have done so while this waited: a chapter that loads now counts only the pages laid out so far,
  // and one that is gone has no page to turn. The turn below would take either for the end of the chapter.
  if (verticalLoad_.loading()) return turnWhileLoading(isForwardTurn);
  if (hadChapter && !chapter()) {
    requestUpdate();
    return false;
  }
  // A page turn is authoritative: do not let a resume/reflow position captured
  // at session start snap the reader back after the incremental build completes.
  placeToOpen.forgetLayout();
  placeFinishedChapter();

  const int curPage = shownPage(0);
  const int pgCount = builtPageCount(0);
  bool moved = true;

  if (isForwardTurn) {
    // Advance within the section while there are (or may still be) more pages: either a built
    // page ahead, or the section is still building or a partial from an earlier build, in which case
    // more pages exist beyond the current watermark and layOutPageToShow() will lay them out. Only when
    // the section is fully built AND we're on its last page do we move to the next spine -- using
    // the live pageCount alone would mistake the build watermark for the end of a giant spine.
    if (curPage < pgCount - 1 || (chapter() && chapter()->mayHaveMorePages())) {
      if (chapter()) chapter()->currentPage++;
    } else {
      moveTo(currentSpineIndex + 1);
    }
  } else {
    bookFinished = false;
    if (curPage > 0) {
      if (chapter()) chapter()->currentPage--;
    } else if (currentSpineIndex > 0) {
      moveTo(currentSpineIndex - 1, PlaceToOpen::atLastPage());
    } else {
      moved = false;  // already on the first page of the book
    }
  }
  lock.unlock();
  autoTurn.noteTurn();
  // A plugin app that replaces the end-of-book screen opens over the last page, before that screen is drawn.
  if (isForwardTurn && endOfBookTakenOver()) return false;
  requestUpdate();
  return moved;
}

bool EpubReaderActivity::remoteShortcut(const RemoteShortcut shortcut) {
  if (!chapterSeen()) return false;
  autoTurn.stop();
  switch (shortcut) {
    case RemoteShortcut::ReaderMenu:
      openReaderMenu();
      return true;
    case RemoteShortcut::SaveQuote:
      startClipSelection();
      return true;
    case RemoteShortcut::Bookmark:
      toggleBookmarkWithMessage();
      return true;
    case RemoteShortcut::Footnotes:
      toggleFootnotes();
      return true;
    case RemoteShortcut::Dictionary:
      openDictionaryWordSelect(/*pageOnScreen=*/true);
      return true;
    case RemoteShortcut::None:
      return false;
  }
  return false;
}

bool EpubReaderActivity::skipPages(const int amount) {
  if (!epub) return false;
  bleturner::acknowledgeLinkNote();
  const bool forward = amount > 0;
  if (isAtEndOfBook()) {
    if (forward) return false;
    onReturnFromEndOfBook();
    requestUpdate();
    return true;
  }
  // Ahead of the lock, which the build holds until it ends: the build ends on the page it showed and
  // would undo this, so it is refused until then, as in pageTurn(). A build never drops its chapter.
  const auto refusedByLoad = [&] {
    if (forward) return false;
    bool refused = false;
    withLoadingChapter([&refused](VerticalSection& loading) {
      if (loading.currentPage <= 0) return;
      loading.requestBuildNotice();
      refused = true;
    });
    return refused;
  };
  if (refusedByLoad()) return false;
  // The render task draws, replaces and drops the chapter.
  const bool hadChapter = chapterSeen();
  RenderLock lock(*this);
  // It may have done so while this waited. Without its chapter a skip back would go to the one before.
  if (refusedByLoad()) return false;
  if (!forward && hadChapter && !chapter()) {
    requestUpdate();
    return false;
  }
  placeFinishedChapter();
  // A chapter that was dropped, but not one that failed, opens again at placeToOpen.
  const bool insideChapter = chapter()
                                 ? shownPage(0) > 0
                                 : failedVerticalSpineIndex != currentSpineIndex &&
                                       failedSectionSpineIndex != currentSpineIndex && placeToOpen.buildTarget() > 0;
  // Back on the book's first page goes nowhere and must not replace a useful origin.
  if (!forward && !insideChapter && currentSpineIndex == 0) return false;
  rememberJumpOrigin();
  autoTurn.noteTurn();
  if (!forward) bookFinished = false;
  if (!forward && insideChapter) {
    if (chapter()) {
      chapter()->currentPage = 0;
    } else {
      moveTo(currentSpineIndex);
    }
  } else {
    moveTo(currentSpineIndex + (forward ? 1 : -1));
  }
  lock.unlock();
  if (forward && endOfBookTakenOver(0)) return false;
  requestUpdate();
  return true;
}

void EpubReaderActivity::onReturnFromEndOfBook() {
  RenderLock lock(*this);
  moveTo(std::max(epub->getSpineItemsCount() - 1, 0), PlaceToOpen::atLastPage());
}

void EpubReaderActivity::onEndOfBookReplaced() {
  bookFinished = true;
  autoTurn.stop();  // as the end-of-book screen does
  // Now, not in the next loop pass: the reader can be closed behind the app before that.
  if (epub) trackFinishedBook(true);
}
