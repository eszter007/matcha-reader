#pragma once

#include <BoardConfig.h>
#include <CrossPointSettings.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalGPIO.h>
#include <HalTiltSensor.h>
#include <Logging.h>
#include <TrustedTime.h>
#include <components/bars/tap-zones.h>

#include <cctype>
#include <ctime>
#include <mutex>
#include <string>
#include <string_view>

#include "BookStats.h"
#include "HapticFeedback.h"
#include "KOReaderCredentialStore.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "activities/ActivityManager.h"
#include "stats/PendingSessions.h"
#include "util/StatsDay.h"

namespace ReaderUtils {

constexpr unsigned long GO_HOME_MS = 1000;
constexpr unsigned long GO_BACK_OR_HOME_MS = GO_HOME_MS;

// The X4 Pro and X4 Classic carry the X4's panel but sit outside isXteinkDevice()
// (that helper also gates power management). Overlay refresh choices are per-panel:
// this family runs the grayscale anti-aliasing pass, so chrome painted over a
// fresh page needs the HALF ghost-cleanup and closing re-renders the page.
inline bool xteinkClassPanel() {
  return gpio.isXteinkDevice() || BoardConfig::isX4Pro() || BoardConfig::isX4Classic() || BoardConfig::isEegoA4();
}

// A button contact is closed right now (HalGPIO::rawInputActive()). Input it cannot read stops the
// build once the loop has debounced it.
inline bool buttonContactClosed() { return gpio.rawInputActive(); }
// A held button or finger: background work yields to it.
inline bool inputHeld() {
  float x = 0.0f;
  float y = 0.0f;
  return gpio.rawInputActive() || (gpio.hasTouch() && gpio.isTouchHeldAt(x, y));
}

// The page-based readers' (XTC, manga) share of Long-Press Menu: with it set to KOSync, true once
// Confirm has been held long enough to start a sync. Same hold and conditions as the EPUB reader.
inline bool confirmHoldStartsSync(MappedInputManager& input) {
  if (BoardConfig::hasTouch() || SETTINGS.longPressMenuFunction != CrossPointSettings::LP_MENU_KOSYNC ||
      !KOREADER_STORE.hasCredentials()) {
    return false;
  }
  return input.wasLongPressed(MappedInputManager::Button::Confirm, GO_HOME_MS);
}
constexpr unsigned long SKIP_HOLD_MS = 700;
constexpr unsigned long BOOKMARK_HOLD_MS = 400;
constexpr unsigned long BOOKMARK_MESSAGE_DURATION_MS = 2500;

// Reading-stats heartbeat interval: one load/add/save round per flush, so this also
// throttles SD writes (see the settings-write throttling rule).
constexpr unsigned long READING_STATS_FLUSH_MS = 5UL * 60UL * 1000UL;

// Flush whole elapsed minutes of the current reading session into READING_STATS_STORE.
//
// Stats used to be written only in the readers' onExit(), so any exit path that never
// runs it -- a hang or watchdog reset on the sleep transition, a battery pull, a crash
// -- silently lost the entire session: days stopped registering and the streak broke
// while page progress (saved on page turns) kept working. Call this periodically from
// the reader's loop() (it self-throttles to one SD write per READING_STATS_FLUSH_MS)
// and with force=true from onExit() to record the sub-interval tail.
//
// The sub-minute remainder is carried forward in sessionStartMs so repeated flushes
// never drop seconds.
//
// bookPath/language attribute the same minutes to one book, and to that day in that language,
// as well as to the day overall (issue #38). Both are const char* rather than std::string:
// this runs on every loop() tick and returns early most of the time, so string parameters
// would mean a heap allocation per tick for arguments almost always thrown away.
// Both are optional: an empty bookPath records only the per-day total, and an empty language is
// the normal case for books that declare none (TXT/XTC, manga converted before meta.bin carried
// a language tag) -- it is filled in on a later flush if the book ever starts declaring one.
// True when no whole minute is left pending: none had accrued, or they were recorded. pause: the time
// from here on is not reading (the end-of-book screen), so the session restarts once nothing is
// pending. The render task flushes too, before it builds the end-of-book stamp, hence the lock.
inline bool flushReadingStats(unsigned long& sessionStartMs, const bool force = false, const char* bookPath = nullptr,
                              const char* language = nullptr, const bool pause = false) {
  static std::mutex flushMutex;
  std::lock_guard<std::mutex> lock(flushMutex);
  if (sessionStartMs == 0) return true;
  const unsigned long elapsed = millis() - sessionStartMs;
  if (!force && elapsed < READING_STATS_FLUSH_MS) return false;
  const uint16_t minutes = static_cast<uint16_t>(elapsed / 60000UL);
  if (minutes == 0) {
    if (pause) sessionStartMs = millis();
    return true;
  }
  // Local-midnight day boundary, so an evening session doesn't get logged against
  // "tomorrow" (UTC midnight is 9am in Japan). Reads the process TZ rule that
  // timezones::applyToClock() installs, which is DST-aware and follows the zone the
  // user picked in Settings > System > Clock -- clockUtcOffsetQ is legacy and no
  // longer tracks that choice. localtime_r into a stack tm: the shared static buffer
  // is not safe with the render task also converting time.
  const time_t now = time(nullptr);
  // The clock is a guess after a power loss on a board without an RTC: hold the minutes until
  // the first sync says which day they belong to (see PendingSessions).
  if (trustedtime::clockEstimated()) {
    if (!pendingsessions::add(static_cast<int64_t>(now), minutes, bookPath, language)) return false;
    sessionStartMs = pause ? millis() : sessionStartMs + static_cast<unsigned long>(minutes) * 60000UL;
    return true;
  }
  struct tm t = {};
  localtime_r(&now, &t);
  // The day counts from Settings > Insights > Day Starts At; the time-of-day bucket uses the clock.
  struct tm day = {};
  statsday::localDate(now, day);
  ReadingStatsStore::Change update;
  update.year = static_cast<uint16_t>(day.tm_year + 1900);
  update.month = static_cast<uint8_t>(day.tm_mon + 1);
  update.day = static_cast<uint8_t>(day.tm_mday);
  update.minutes = minutes;
  if (update.year >= 2020) update.timeOfDay = ReadingStatsStore::timeOfDay(t.tm_hour);  // an unset clock has no hour
  update.bookPath = bookPath;
  update.language = language;
  // Not written: keep the minutes pending (sessionStartMs unchanged) for the next flush.
  if (!READING_STATS_STORE.record(update)) return false;
  // Per-book day history (see BookStats). Loaded and dropped here: nothing stays in DRAM.
  if (bookPath && *bookPath && !BookStats::addMinutes(bookPath, update.year, update.month, update.day, minutes)) {
    LOG_ERR("STATS", "book stats update failed (%u min not attributed)", minutes);
  }
  sessionStartMs = pause ? millis() : sessionStartMs + static_cast<unsigned long>(minutes) * 60000UL;
  return true;
}
enum ReaderTouchAction : freeink::ui::ActionId {
  READER_TOUCH_PREV = 1,
  READER_TOUCH_NEXT = 3,
};

inline bool gestureAllowsSwipe(const uint8_t gesture) {
  return gesture == CrossPointSettings::TAP_AND_SWIPE || gesture == CrossPointSettings::SWIPE_ONLY ||
         gesture == CrossPointSettings::INVERTED_SWIPE;
}

// INVERTED_SWIPE is to swipes what INVERTED_TAP is to taps: the gesture that advances a page runs
// the other way, for right-to-left vertical Japanese. Composed with rtlBook in
// detectTouchPageTurn(), so an RTL book read with Inverted Swipe ends up back at LTR directions.
inline bool gestureInvertsSwipe(const uint8_t gesture) { return gesture == CrossPointSettings::INVERTED_SWIPE; }

inline bool gestureAllowsTap(const uint8_t gesture) {
  return gesture == CrossPointSettings::TAP_AND_SWIPE || gesture == CrossPointSettings::TAP_ONLY ||
         gesture == CrossPointSettings::INVERTED_TAP;
}

// No page-turn gesture uses taps, so a short tap on a word is free: it looks the word up and a hold
// starts a clipping. A tap on empty space keeps the reader menu.
// A tap on a word looks it up whenever no page turn claims the tap: touch controls off, or both
// page-turn gestures without a tap.
inline bool tapLooksUp(const MappedInputManager& input) {
  if (!input.hasTouch()) return false;
  if (!SETTINGS.touchReaderControls) return true;
  return !gestureAllowsTap(SETTINGS.pageTurnGesture) && !gestureAllowsTap(SETTINGS.previousPageGesture);
}

inline bool isRtlBookLanguage(std::string_view tag) {
  if (tag.size() < 2 || (tag.size() > 2 && tag[2] != '-' && tag[2] != '_')) return false;
  const auto first = std::tolower(static_cast<unsigned char>(tag[0]));
  const auto second = std::tolower(static_cast<unsigned char>(tag[1]));
  return (first == 'h' && second == 'e') || (first == 'i' && second == 'w') || (first == 'a' && second == 'r') ||
         (first == 'f' && second == 'a');
}

inline void applyOrientation(GfxRenderer& renderer, const uint8_t orientation) {
  switch (orientation) {
    case CrossPointSettings::ORIENTATION::PORTRAIT:
      renderer.setOrientation(GfxRenderer::Orientation::Portrait);
      break;
    case CrossPointSettings::ORIENTATION::LANDSCAPE_CW:
      renderer.setOrientation(GfxRenderer::Orientation::LandscapeClockwise);
      break;
    case CrossPointSettings::ORIENTATION::INVERTED:
      renderer.setOrientation(GfxRenderer::Orientation::PortraitInverted);
      break;
    case CrossPointSettings::ORIENTATION::LANDSCAPE_CCW:
      renderer.setOrientation(GfxRenderer::Orientation::LandscapeCounterClockwise);
      break;
    default:
      break;
  }
}

struct PageTurnResult {
  bool prev;
  bool next;
  bool fromTilt;
};

// orientationOverride (>= 0) resolves the front pair against that orientation instead of the live
// one, for a viewer that rotates the display to fit its content. reversed swaps what "previous" and
// "next" mean, for content that reads right-to-left; it is applied to the RESULT rather than to the
// button lookups, so it covers the front pair and the side buttons together and cannot fall out of
// step with them, and tilt turns swap with them for the same reason.
//
// Private: callers use detectPageTurn() or detectPageTurnForOrientation() below, which cannot be
// confused for one another at a call site.
inline PageTurnResult detectPageTurnImpl(const MappedInputManager& input, const bool reversed,
                                         const int orientationOverride) {
  const bool usePress = SETTINGS.longPressButtonBehavior == SETTINGS.OFF;
  const bool tiltNext = SETTINGS.tiltPageTurn && halTiltSensor.wasTiltedForward();
  const bool tiltPrev = SETTINGS.tiltPageTurn && halTiltSensor.wasTiltedBack();
  // The FRONT pair turns pages, whichever screen axis that pair currently serves: left/right in
  // portrait, up/down in landscape. Naming ScreenLeft/ScreenRight outright would bind the SIDE
  // buttons in landscape -- they already turn pages through PageBack/PageForward, so the front
  // buttons would simply do nothing, which is what happened. It also must not reach the side
  // buttons by another name: their page-turn role is the user's to rebind via the per-button
  // side actions.
  const auto prevButton = orientationOverride >= 0 ? input.frontPairPrevious(static_cast<uint8_t>(orientationOverride))
                                                   : input.frontPairPrevious();
  const auto nextButton =
      orientationOverride >= 0 ? input.frontPairNext(static_cast<uint8_t>(orientationOverride)) : input.frontPairNext();
  const auto pageButtonTriggered = [&](const MappedInputManager::Button button) {
    if (usePress) return input.wasPressed(button);
    return input.wasLongPressed(button, SKIP_HOLD_MS) || input.wasReleased(button);
  };
  const bool prev =
      tiltPrev || pageButtonTriggered(MappedInputManager::Button::PageBack) || pageButtonTriggered(prevButton);
  const bool next = input.homeButtonAction() == HomeButtonAction::NextPage || tiltNext ||
                    pageButtonTriggered(MappedInputManager::Button::PageForward) || pageButtonTriggered(nextButton);
  // Explicit page bindings: the X3/X4 per-button side actions and the power-button page
  // shortcuts. These name a DIRECTION the user chose by hand, so Reversed Page Turn does not
  // apply to them -- they are added after the swap below, and a button set to "Next Page"
  // advances in a tategaki book exactly as it does in a horizontal one. The shared roles keep
  // being reversed, which is what that setting is for.
  const bool explicitPrev = input.sideActionFired(CrossPointSettings::SIDE_BTN_PREV_PAGE) ||
                            input.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::PWR_PREV_PAGE);
  const bool explicitNext =
      input.sideActionFired(CrossPointSettings::SIDE_BTN_NEXT_PAGE) ||
      (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::PAGE_TURN && input.wasPowerSingleClick());
  const bool tilt = tiltPrev || tiltNext;
  if (reversed) return {next || explicitPrev, prev || explicitNext, tilt};
  return {prev || explicitPrev, next || explicitNext, tilt};
}

// Page turns resolved against the live orientation -- the normal case.
inline PageTurnResult detectPageTurn(const MappedInputManager& input, const bool reversed = false) {
  return detectPageTurnImpl(input, reversed, -1);
}

// Page turns resolved against an explicit orientation, for a viewer that rotates the DISPLAY to fit
// its content. A separate name rather than a defaulted parameter on detectPageTurn(): an extra
// numeric argument there would bind silently to whatever the parameter happens to be, so a caller
// passing an orientation could compile into something else entirely.
inline PageTurnResult detectPageTurnForOrientation(const MappedInputManager& input, const bool reversed,
                                                   const uint8_t orientation) {
  return detectPageTurnImpl(input, reversed, static_cast<int>(orientation));
}

// A short power-button click closes the dictionary / word-lookup screens, but only when that same
// click is what opens them (SHORT_PWRBTN::WORD_LOOKUP). The button sits under the holding hand's
// index finger, so entering AND leaving with it is what makes the shortcut one-handed -- opening
// with the power button and having to reach across for Back defeats the point.
//
// Left alone under every other shortPwrBtn value: Sleep, Page Turn, Force Refresh and Footnotes
// each own the click elsewhere, and a lookup screen must not swallow it from them.
//
// The Down term mirrors the open paths (EpubReaderActivity, MangaReaderActivity) exactly: a power
// release that arrives in the SAME input update as a Down release is the Power+Down screenshot
// combo being let go, not a request to leave, so the screen survives being screenshotted. Down held
// on its own is not consulted -- only the two releases coinciding.
// A short power click inside the word-lookup panel, when the user has bound the short click to
// Word Lookup. What it DOES depends on the view: on the page it selects the highlighted word;
// in the definition it closes the dictionary outright.
inline bool wordLookupPowerClick(const MappedInputManager& input) {
  return input.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::WORD_LOOKUP);
}

// Stepping inside a panel that has no pages of its own (word select, a definition): the X3/X4
// side actions and the power-button page shortcuts all say "previous/next page", so inside a panel
// they move its cursor. One helper for all three lookup views, so a binding cannot work in one and
// be missing from another -- power-as-Previous used to reach none of them.
enum class PanelStep : uint8_t { None, Previous, Next };

inline PanelStep lookupPanelStep(const MappedInputManager& input) {
  if (input.sideActionFired(CrossPointSettings::SIDE_BTN_PREV_PAGE)) return PanelStep::Previous;
  if (input.sideActionFired(CrossPointSettings::SIDE_BTN_NEXT_PAGE)) return PanelStep::Next;
  if (input.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::PWR_PREV_PAGE)) return PanelStep::Previous;
  if (input.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::PAGE_TURN)) return PanelStep::Next;
  return PanelStep::None;
}

// Every lookup screen reads a button the same way: a short press moves on, a hold skips. The hold
// is the reader's own chapter-skip hold, and wasLongPressed() swallows the release that follows,
// so a hold never also counts as a press.
enum class LookupPress : uint8_t { None, Press, Hold };

inline LookupPress lookupPress(const MappedInputManager& input, const MappedInputManager::Button button) {
  if (input.wasLongPressed(button, SKIP_HOLD_MS)) return LookupPress::Hold;
  return input.wasReleased(button) ? LookupPress::Press : LookupPress::None;
}

// The lookup screens where every pair does the same: the first button pressed or held, with
// `delta` +1 for Down/Right and -1 for Up/Left.
inline LookupPress lookupPressAny(const MappedInputManager& input, int& delta) {
  using Button = MappedInputManager::Button;
  for (const Button button : {Button::ScreenDown, Button::ScreenRight, Button::ScreenUp, Button::ScreenLeft}) {
    const LookupPress press = lookupPress(input, button);
    if (press != LookupPress::None) {
      delta = button == Button::ScreenDown || button == Button::ScreenRight ? 1 : -1;
      return press;
    }
  }
  return LookupPress::None;
}

// A side button bound to Word Lookup: it opens the panel from the reader and closes it from
// inside, so the one button toggles.
inline bool wordLookupSideToggle(const MappedInputManager& input) {
  return input.sideActionFired(CrossPointSettings::SIDE_BTN_WORD_LOOKUP);
}

struct TouchPageTurn {
  bool prev;
  bool next;
  unsigned long heldMs;
};

// `reversed` is the Reversed Page Turn toggle in effect for this book: it reverses taps and swipes
// outright, so an Inverted Tap or Inverted Swipe gesture cannot cancel it out.
inline TouchPageTurn detectTouchPageTurn(const GfxRenderer& renderer, const MappedInputManager& input,
                                         const bool rtlBook = false, const bool reversed = false) {
  TouchPageTurn result{false, false, 0};
  if (!SETTINGS.touchReaderControls || !input.hasTouch()) {
    return result;
  }

  // A slow swipe never becomes a long-press chapter skip. Each direction's own gesture decides
  // whether it accepts swipes and whether it reads them inverted; both inversions compose with
  // rtlBook the same way the tap zones below do.
  const auto dir = input.wasSwipe();
  if (dir != MappedInputManager::SwipeDir::None) {
    const bool nextInverted = reversed || (gestureInvertsSwipe(SETTINGS.pageTurnGesture) != rtlBook);
    const bool prevInverted = reversed || (gestureInvertsSwipe(SETTINGS.previousPageGesture) != rtlBook);
    result.next = dir == (nextInverted ? MappedInputManager::SwipeDir::Right : MappedInputManager::SwipeDir::Left) &&
                  gestureAllowsSwipe(SETTINGS.pageTurnGesture);
    result.prev = dir == (prevInverted ? MappedInputManager::SwipeDir::Left : MappedInputManager::SwipeDir::Right) &&
                  gestureAllowsSwipe(SETTINGS.previousPageGesture);
    return result;
  }

  const bool nextTaps = gestureAllowsTap(SETTINGS.pageTurnGesture);
  const bool prevTaps = gestureAllowsTap(SETTINGS.previousPageGesture);
  if (!nextTaps && !prevTaps) {
    return result;
  }

  int x = 0;
  int y = 0;
  if (!input.wasScreenTapped(x, y)) {
    return result;
  }

  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  // The centered reader-menu tap target (isTouchMenuTap below) keeps priority
  // over the page-turn zones.
  if (SETTINGS.showReaderMenu == CrossPointSettings::READER_MENU_TAP && x >= width / 3 && x < width - width / 3 &&
      y >= height / 3 && y < height - height / 3) {
    return result;
  }

  // Give the whole page to the sole tap-enabled direction. When both accept
  // taps, split at the left third. RTL books and Inverted Tap each reverse
  // the shared zones.
  const bool inverted = reversed || ((SETTINGS.pageTurnGesture == CrossPointSettings::INVERTED_TAP ||
                                      SETTINGS.previousPageGesture == CrossPointSettings::INVERTED_TAP) != rtlBook);
  const bool nextZone = inverted ? x < (width * 2) / 3 : x >= width / 3;
  result.next = nextTaps && (!prevTaps || nextZone);
  result.prev = prevTaps && (!nextTaps || !nextZone);
  result.heldMs = gpio.lastTouchHeldMs();
  return result;
}

// Tap in the center third of the screen: the tap path into the reader menu on
// every touch board. detectTouchPageTurn() excludes this centered rectangle,
// so it remains free in tap mode. The Off/Swipe Up
// alternatives are only surfaced on home-key boards (SettingsList), where the
// menu stays reachable through the key's long-press function.
// The centre third of the screen, where a tap opens the reader menu when Show Reader Menu is Tap.
inline bool isInTouchMenuZone(const GfxRenderer& renderer, const int x, const int y) {
  if (SETTINGS.showReaderMenu != CrossPointSettings::READER_MENU_TAP) return false;
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int zoneWidth = width / 3;
  const int zoneHeight = height / 3;
  return x >= zoneWidth && x < width - zoneWidth && y >= zoneHeight && y < height - zoneHeight;
}

// Touch off disables the tap like other page taps. The menu then needs Confirm
// or a power-button shortcut; the control center can turn touch back on.
inline bool isTouchMenuTap(const GfxRenderer& renderer, const MappedInputManager& input) {
  if (!input.hasTouch()) return false;
  if (!SETTINGS.touchReaderControls) return false;
  int x = 0;
  int y = 0;
  return input.wasScreenTapped(x, y) && isInTouchMenuZone(renderer, x, y);
}

// Reader menu opens on the menu edge-swipe or a center-third tap. Home-key
// actions are configured separately from screen gestures.
// Swipe Up still opens the menu with touch off; the center tap does not.
// A vertical swipe inside a dictionary panel: +1 to read further down a long entry (finger moves
// up, as when scrolling on a phone), -1 to go back up, 0 otherwise. Independent of
// touchReaderControls on purpose -- that setting chooses how PAGES turn, and scrolling an entry
// that does not fit is a different gesture that should work whatever it is set to. Horizontal
// swipes are left to detectTouchPageTurn, and edge-anchored swipes to their own gestures (Home,
// menu, light panel), so neither is stolen here.
inline int definitionScrollSwipe(const MappedInputManager& input) {
  if (!input.hasTouch()) return 0;
  if (input.wasHomeGesture() || input.wasMenuGesture() || input.wasLightPanelGesture()) return 0;
  switch (input.wasSwipe()) {
    case MappedInputManager::SwipeDir::Up:
      return 1;
    case MappedInputManager::SwipeDir::Down:
      return -1;
    default:
      return 0;
  }
}

inline bool isTouchMenuGesture(const GfxRenderer& renderer, const MappedInputManager& input) {
  if (!input.hasTouch()) return false;
  if (input.wasMenuGesture()) return true;
  // Bottom-edge up-swipe variant: only selectable on home-key boards, where
  // Home is the capacitive key and the bottom edge is otherwise unused.
  if (SETTINGS.showReaderMenu == CrossPointSettings::READER_MENU_SWIPE_UP && input.wasReaderMenuSwipeUp()) {
    return true;
  }
  return isTouchMenuTap(renderer, input);
}

// One helper, blocking or deferred: the async form starts the refresh and
// returns so the caller can overlap CPU work with the panel's refresh time.
// Async callers must not touch the framebuffer until
// renderer.waitRefreshComplete() and must rebuild the differential baseline
// before the next page turn (the tiled grayscale cleanup does).
inline void displayWithRefreshCycle(const GfxRenderer& renderer, int& pagesUntilFullRefresh, bool async = false) {
  const auto mode = (pagesUntilFullRefresh <= 1) ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH;
  if (async) {
    renderer.displayBufferAsync(mode);
  } else {
    renderer.displayBuffer(mode);
  }
  if (pagesUntilFullRefresh <= 1) {
    pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
  } else {
    pagesUntilFullRefresh--;
  }
}

// The periodic cleanup for a page whose grayscale planes follow, now or later: a HALF refresh
// that scrubs ghosts, then the preconditioning X3 needs before any planes are written. False
// when it is not due. A promoted refresh (the control center's Refresh tile) makes it due: a
// grayscale base is no displayBuffer() and would leave the promotion queued for a later screen.
// `planesFollowNow`: Combined-base panels (Paper Mono) then defer the base so base and planes go
// out as one waveform; planes that may never come (a panel's deferred upgrade) need it shown now.
inline bool cleanGrayBaseIfDue(const GfxRenderer& renderer, int& pagesUntilFullRefresh, const bool planesFollowNow) {
  if (pagesUntilFullRefresh > 1 && !renderer.refreshPromotionPending()) return false;
  if (planesFollowNow && renderer.grayscaleCapabilities().base == HalDisplay::GrayscaleBase::Combined) {
    renderer.displayGrayscaleBase(renderer.takePromotedRefresh(HalDisplay::HALF_REFRESH));
  } else {
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
    renderer.preconditionGrayscale();
  }
  pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
  return true;
}

// Display the B/W base of a page whose grayscale planes follow, on the refresh cadence: the
// cleanup above when due, else the grayscale base pass (X3's differential base; plain FAST
// elsewhere; deferred on Paper Mono).
inline void displayGrayBaseWithRefreshCycle(const GfxRenderer& renderer, int& pagesUntilFullRefresh) {
  if (cleanGrayBaseIfDue(renderer, pagesUntilFullRefresh, /*planesFollowNow=*/true)) return;
  renderer.displayGrayscaleBase(HalDisplay::FAST_REFRESH);
  pagesUntilFullRefresh--;
}

// Book page presentation: lets the panel use its reading waveform.
struct ReaderRefreshScope {
  ReaderRefreshScope() { display.setReaderRefresh(true); }
  ~ReaderRefreshScope() { display.setReaderRefresh(false); }
  ReaderRefreshScope(const ReaderRefreshScope&) = delete;
  ReaderRefreshScope& operator=(const ReaderRefreshScope&) = delete;
};

struct BackNavCallback {
  void* ctx;
  void (*fn)(void*);
};

// Returns true if the back button was consumed (caller should return).
// Long press (>= GO_BACK_OR_HOME_MS):
// - default: go to file browser
// - with backShortToFileBrowser: go home
// Short press (< GO_BACK_OR_HOME_MS):
// - default: go home
// - with backShortToFileBrowser: go to file browser.
inline bool handleBackNavigation(const MappedInputManager& mappedInput, ActivityManager& activityManager,
                                 const char* filePath, BackNavCallback goHome) {
  if (mappedInput.homeButtonAction() == HomeButtonAction::FileBrowser) {
    activityManager.goToFileBrowser(filePath);
    return true;
  }

  // The reading surface deliberately has no left-edge swipe-to-exit path: in
  // swipe page-turn mode a right swipe must page back instead. Home remains
  // available through the board's dedicated Home gesture/key. Back swipes stay
  // available in menus and other activities; only this reader-surface handler
  // ignores them. Physical Back buttons are unaffected: isPressed() is
  // button-only, and this guard skips just the gesture's own release frame.
  if (mappedInput.wasBackGesture()) {
    return false;
  }

  const bool isBackSharedWithPower = (BoardConfig::ACTIVE.input.back == BoardConfig::ACTIVE.input.power &&
                                      BoardConfig::ACTIVE.input.back != BoardConfig::PIN_UNASSIGNED);
  const bool backTriggered =
      (!isBackSharedWithPower && mappedInput.wasLongPressed(MappedInputManager::Button::Back, GO_BACK_OR_HOME_MS)) ||
      (mappedInput.wasReleased(MappedInputManager::Button::Back) &&
       (!isBackSharedWithPower || mappedInput.getHeldTime() < GO_BACK_OR_HOME_MS));
  if (!backTriggered) return false;

  const bool longPress = mappedInput.getHeldTime() >= GO_BACK_OR_HOME_MS;
  if (longPress != SETTINGS.backShortToFileBrowser) {
    activityManager.goToFileBrowser(filePath);
  } else {
    goHome.fn(goHome.ctx);
  }
  return true;
}

}  // namespace ReaderUtils
