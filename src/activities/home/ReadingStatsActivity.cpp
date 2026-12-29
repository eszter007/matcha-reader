#include "ReadingStatsActivity.h"

#include <GfxRenderer.h>
#include <HalClock.h>
#include <I18n.h>
#include <Memory.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "ReadingStatsStore.h"
#include "activities/ActivityManager.h"
#include "activities/home/StatsSyncActivity.h"
#include "components/HomeTabBar.h"
#include "components/StatsWidgets.h"
#include "components/UITheme.h"
#include "components/icons/flame.h"
#include "components/icons/stats_icons.h"
#include "fontIds.h"
#include "stats/StatsSync.h"
#include "util/DateFormat.h"

namespace {
using StatsWidgets::dayLabel;
using StatsWidgets::getToday;
using Today = StatsWidgets::Today;

// Adapters letting StatsWidgets read the global store without knowing its type. ctx is the
// language code, or nullptr for All languages.
void statsMonthStatus(const void* ctx, const uint16_t year, const uint8_t month, bool out[32]) {
  if (ctx) {
    READING_STATS_STORE.getMonthStatus(static_cast<const char*>(ctx), year, month, out);
  } else {
    READING_STATS_STORE.getMonthStatus(year, month, out);
  }
}
int statsDaysReadInMonth(const void* ctx, const uint16_t year, const uint8_t month) {
  return ctx ? READING_STATS_STORE.getDaysReadInMonth(static_cast<const char*>(ctx), year, month)
             : READING_STATS_STORE.getDaysReadInMonth(year, month);
}
// This card's minutes only: with All devices on, a day another device read can show none.
uint16_t statsMinutesOnDay(const void* ctx, const uint16_t year, const uint8_t month, const uint8_t day) {
  return ctx ? READING_STATS_STORE.getMinutesForDay(static_cast<const char*>(ctx), year, month, day)
             : READING_STATS_STORE.getMinutesForDay(year, month, day);
}

// "best 1h 12m on Nov 8"; the year is shown when it is not this one.
void formatBestDay(char* out, const size_t size, const ReadingStatsStore::BestDay& best, const uint16_t thisYear) {
  char duration[16];
  if (best.minutes >= 60) {
    snprintf(duration, sizeof(duration), "%uh %um", best.minutes / 60u, best.minutes % 60u);
  } else {
    snprintf(duration, sizeof(duration), "%um", static_cast<unsigned>(best.minutes));
  }
  char abbrev[16];
  char date[32];
  formatDate(date, sizeof(date), best.year == thisYear ? tr(STR_DAY_MONTH_FORMAT) : tr(STR_DATE_FORMAT), best.year,
             best.month, best.day, StatsWidgets::monthAbbrev(best.month, abbrev, sizeof(abbrev)));
  snprintf(out, size, tr(STR_BEST_DAY_FORMAT), duration, date);
}
}  // namespace

const char* ReadingStatsActivity::selectedCode() const {
  const int index = selectedLanguage - 1;
  if (index < 0 || index >= static_cast<int>(languages.size())) return nullptr;
  return languages[index].code;
}

std::string ReadingStatsActivity::makeLanguageLabel(const char* code) {
  if (!code[0]) return tr(STR_LANGUAGE_UNKNOWN);
  // Endonym from the UI-language list; those strings are in flash already, so this costs no
  // table of its own.
  if (const char* name = I18n::languageNameForCode(code)) return name;
  // No UI for this language (say "zh"): show the bare tag rather than mislabel it.
  std::string out(code);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](const char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c; });
  return out;
}

void ReadingStatsActivity::openLanguageMenu() {
  languageMenu.show(StrId::STR_LANGUAGE, languageLabels, selectedLanguage, [this](const int choice) {
    if (choice != selectedLanguage) {
      selectedLanguage = choice;
      scrollOffset = 0;
      selectedDay = 0;
    }
    requestUpdate();
  });
  requestUpdate();
}

void ReadingStatsActivity::ringSetFocus(const TabRing::Focus focus, const bool atEnd) {
  refreshFocused = false;
  tabFocus = focus == TabRing::Focus::BottomBar ? HomeTabBar::slotOf(HomeTab::Stats) : -1;
  // The top of the ring is the top of the page, where the tabs are; coming up out of the bar
  // lands at the page's end.
  if (focus == TabRing::Focus::TopTabs) scrollOffset = 0;
  if (focus == TabRing::Focus::Content) scrollOffset = atEnd ? maxScrollOffset : 0;
}

void ReadingStatsActivity::onEnter() {
  Activity::onEnter();
  stats_.emplace(statsSync::insightsAccountKey());
  languages.clear();
  READING_STATS_STORE.getLanguages(languages);
  readsOnlyCharLanguages = std::all_of(languages.begin(), languages.end(), [](const auto& language) {
    return language.code[0] == '\0' || ReadingStatsStore::countsCharacters(language.code);
  });
  if (!SETTINGS.showLanguageStats) languages.clear();
  if (SETTINGS.hideUnknownLanguages) {
    languages.erase(std::remove_if(languages.begin(), languages.end(),
                                   [](const ReadingStatsStore::LanguageSummary& l) { return l.code[0] == '\0'; }),
                    languages.end());
  }
  // The store sorts by minutes read; books of no language go last whatever their minutes.
  std::stable_partition(languages.begin(), languages.end(),
                        [](const ReadingStatsStore::LanguageSummary& l) { return l.code[0] != '\0'; });
  languageLabels.clear();
  languageLabels.reserve(languages.size() + 1);
  languageLabels.emplace_back(tr(STR_STATS_ALL_LANGUAGES));
  std::transform(languages.begin(), languages.end(), std::back_inserter(languageLabels),
                 [](const ReadingStatsStore::LanguageSummary& l) { return makeLanguageLabel(l.code); });
  const Today today = getToday();
  calYear = today.year;
  calMonth = today.month;
  requestUpdate();
}

void ReadingStatsActivity::onExit() {
  stats_.reset();
  Activity::onExit();
}

void ReadingStatsActivity::stepMonth(const int delta) {
  // Cleared first, so a frame drawn in between is less likely to mark the day in the new month.
  selectedDay = 0;
  StatsWidgets::stepMonth(calYear, calMonth, delta);
  requestUpdate();
}

bool ReadingStatsActivity::handleCalendarTap() {
  int tx = 0;
  int ty = 0;
  // Under the header or the tab bar the calendar is scrolled out of sight.
  if (!mappedInput.wasScreenTapped(tx, ty) || ty < tapTop || ty >= tapBottom) return false;
  const StatsWidgets::MonthSource source{selectedCode(), statsMonthStatus, statsDaysReadInMonth, statsMinutesOnDay};
  const auto tap = StatsWidgets::calendarTapAt(monthNav, source, calYear, calMonth, selectedDay, tx, ty);
  if (!tap.used) {
    // A tap beside the days hides the selected one, and still reaches what it landed on.
    if (selectedDay != 0) {
      selectedDay = 0;
      requestUpdate();
    }
    return false;
  }
  if (tap.monthStep != 0) {
    haptic_feedback::touchAction();
    stepMonth(tap.monthStep);
  } else if (tap.day != selectedDay) {
    selectedDay = tap.day;
    haptic_feedback::touchAction();
    requestUpdate();
  }
  return true;
}

// Replaces this screen, so the stats tables are freed before WiFi and TLS need the heap.
// Also sets the clock: joining Wi-Fi does that only in some cases, and not when Wi-Fi is already up.
void ReadingStatsActivity::startRefresh() {
  auto sync = makeUniqueNoThrow<StatsSyncActivity>(renderer, mappedInput, StatsSyncActivity::Origin::Insights,
                                                   /*syncClock=*/true);
  if (!sync) return showLowMemory();
  activityManager.replaceActivity(std::move(sync));
}

void ReadingStatsActivity::loop() {
  if (languageMenu.handleInput(mappedInput, [this] { requestUpdate(); })) return;
  if (TabRing::handleInput(*this, mappedInput, renderer) != TabRing::Result::None) return;
  // Tap leaves Insights, hold goes home; same gesture as the language screen.
  if (backLongPressFired) {
    if (!mappedInput.isPressed(MappedInputManager::Button::Back)) backLongPressFired = false;
    return;
  }
  if (mappedInput.isPressed(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() >= StatsWidgets::HOME_HOLD_MS) {
    backLongPressFired = true;
    onGoHome();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < StatsWidgets::HOME_HOLD_MS) {
    finish();
    return;
  }
  if (tabFocus >= 0) {
    // Cursor in the bar: Up goes back to the end of the page, Down carries on to its top.
    if (mappedInput.wasPressed(MappedInputManager::Button::ScreenUp)) TabRing::step(*this, -1);
    if (mappedInput.wasPressed(MappedInputManager::Button::ScreenDown)) TabRing::step(*this, 1);
    return;
  }
  // Confirm opens the language menu, on the release so the menu does not take it as its own;
  // without a menu it carries on into the bottom bar.
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (refreshFocused) {
      startRefresh();
    } else if (hasLanguageMenu()) {
      openLanguageMenu();
    } else if (TabRing::hasBottomBar(*this)) {
      TabRing::leaveContent(*this, 1);
    }
    return;
  }
  {
    int tx = 0;
    int ty = 0;
    if (titleHit.width > 0 && mappedInput.wasScreenTapped(tx, ty) && tx >= titleHit.x &&
        tx < titleHit.x + titleHit.width && ty >= titleHit.y && ty < titleHit.y + titleHit.height) {
      haptic_feedback::touchAction();
      openLanguageMenu();
      return;
    }
  }
  // Tapping a chevron steps the month, the touch equivalent of the Left/Right keys
  // below -- which resolve to front buttons a touch board does not have. Tapping a day shows its time.
  if (handleCalendarTap()) return;
  {
    int tx = 0;
    int ty = 0;
    if (refreshRow.width > 0 && mappedInput.wasScreenTapped(tx, ty) && tx >= refreshRow.x &&
        tx < refreshRow.x + refreshRow.width && ty >= refreshRow.y && ty < refreshRow.y + refreshRow.height) {
      haptic_feedback::touchAction();
      startRefresh();
      return;
    }
  }
  // Left/Right to navigate calendar months
  if (mappedInput.wasReleased(MappedInputManager::Button::ScreenLeft)) stepMonth(-1);
  if (mappedInput.wasReleased(MappedInputManager::Button::ScreenRight)) stepMonth(+1);
  // Swipe to scroll, a page at a time — the same gesture and direction the
  // lists use (swipe up to go forward). The keys below stay the fine control.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    const int delta = swipe == MappedInputManager::SwipeDir::Up ? scrollPageHeight : -scrollPageHeight;
    const int target = std::clamp(scrollOffset + delta, 0, maxScrollOffset);
    if (target != scrollOffset) {
      scrollOffset = target;
      requestUpdate();
    }
    return;
  }

  // Up/Down to scroll
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenDown}, [this] {
    if (scrollOffset < maxScrollOffset) {
      scrollOffset += 40;
      if (scrollOffset > maxScrollOffset) scrollOffset = maxScrollOffset;
      requestUpdate();
      return;
    }
    // Bottom of the page: the next Down focuses Refresh Stats, the one after carries on into the
    // bottom bar.
    if (!refreshFocused) {
      refreshFocused = true;
      requestUpdate();
      return;
    }
    if (TabRing::hasBottomBar(*this)) TabRing::leaveContent(*this, 1);
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenUp}, [this] {
    if (refreshFocused) {
      refreshFocused = false;
      requestUpdate();
      return;
    }
    if (scrollOffset > 0) {
      scrollOffset -= 40;
      if (scrollOffset < 0) scrollOffset = 0;
      requestUpdate();
    }
  });
}

void ReadingStatsActivity::render(RenderLock&&) {
  if (languageMenu.processRender(renderer, mappedInput)) return;
  renderer.clearScreen();

  auto& theme = UITheme::getInstance();
  auto metrics = theme.getMetrics();
  Rect screen = theme.getScreenSafeArea(renderer, true, false);
  // The tab bar replaces the hints at the bottom, so the scrollable area ends where it begins.
  if (HomeTabBar::enabled()) screen.height = HomeTabBar::top(renderer) - screen.y;

  // The first card sits 8px below headerBottom. Without a header rule it lines up with the
  // Library covers, which sit 4px below the header band.
  const bool headerRule = !UITheme::hasCoverGridHome() && metrics.headerUnderlineSize > 0;
  const int headerGap = headerRule ? metrics.verticalSpacing : 4 - 8;
  // The header sits where every other screen draws it, ignoring the bezel inset.
  const int headerBottom = metrics.topPadding + metrics.headerHeight + headerGap;
  const int contentTop = headerBottom - scrollOffset;

  // Draw header AFTER content so it covers scrolled text underneath.
  // Content is drawn first, then the header area is cleared and redrawn on top.
  const int cardMargin = 20 - UITheme::sideMarginTrim();
  const int cardX = screen.x + cardMargin;
  const int cardW = screen.width - 2 * cardMargin;

  const Today today = getToday();
  // nullptr for All languages: the store keeps unfiltered totals separate from the per-language
  // ones, and "" is a real bucket (books that declare no language).
  const char* code = selectedCode();
  const int streak = code ? READING_STATS_STORE.getStreak(code, today.year, today.month, today.day)
                          : READING_STATS_STORE.getStreak(today.year, today.month, today.day);
  const uint16_t weekMinutes = code ? READING_STATS_STORE.getMinutesThisWeek(code, today.year, today.month, today.day)
                                    : READING_STATS_STORE.getMinutesThisWeek(today.year, today.month, today.day);
  bool weekDays[7] = {};
  if (code) {
    READING_STATS_STORE.getWeekStatus(code, today.year, today.month, today.day, today.dow, weekDays);
  } else {
    READING_STATS_STORE.getWeekStatus(today.year, today.month, today.day, today.dow, weekDays);
  }

  // The header goes first and the content is clipped below it: the first card may overlap the
  // bottom of the header box. With a language chosen the title names it, and with more than one
  // choice the title opens the menu.
  const auto savedClip = renderer.getClipRect();
  {
    const Rect headerRect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight};
    const char* title = tr(STR_STATS);
    const char* suffix = selectedLanguage > 0 ? languageLabels[selectedLanguage].c_str() : nullptr;
    if (hasLanguageMenu()) {
      BaseTheme::MenuHeaderHits hits;
      BaseTheme::drawMenuHeader(renderer, headerRect, title, HomeTabBar::showsBackButton(true),
                                tabFocus < 0 && !refreshFocused && !mappedInput.hasTouch(), &hits,
                                /*filesFocused=*/false, /*filesButton=*/false, suffix);
      titleHit = hits.title;
    } else {
      titleHit = Rect{};
      GUI.drawHeader(renderer, headerRect, title, nullptr, HomeTabBar::showsBackButton(true), -1);
    }
    renderer.setClipRect(0, headerBottom + 8, renderer.getScreenWidth(), renderer.getScreenHeight() - headerBottom - 8);
  }

  int y = contentTop + 8;

  // ==================== STREAK WIDGET ====================
  const uint16_t todayMinutes = code ? READING_STATS_STORE.getMinutesForDay(code, today.year, today.month, today.day)
                                     : READING_STATS_STORE.getMinutesForDay(today.year, today.month, today.day);
  y += StatsWidgets::drawStreakCard(renderer, cardX, y, cardW, streak, todayMinutes, weekMinutes, weekDays, today.dow) +
       16;

  // ==================== 4 STAT CARDS (2x2) ====================
  const int booksFinished =
      code ? static_cast<int>(READING_STATS_STORE.getBooksFinished(code)) : READING_STATS_STORE.getBooksFinished();
  const int daysRead = code ? READING_STATS_STORE.getDaysRead(code) : READING_STATS_STORE.getDaysRead();
  const uint32_t totalMin = code ? READING_STATS_STORE.getTotalMinutes(code) : READING_STATS_STORE.getTotalMinutes();
  const int longestStreak = code ? READING_STATS_STORE.getLongestStreak(code) : READING_STATS_STORE.getLongestStreak();

  char booksBuf[16], daysBuf[16], timeBuf[16], streakLBuf[16];
  snprintf(booksBuf, sizeof(booksBuf), "%d", booksFinished);
  snprintf(daysBuf, sizeof(daysBuf), "%d", daysRead);
  if (totalMin >= 60)
    snprintf(timeBuf, sizeof(timeBuf), "%dh", static_cast<int>(totalMin / 60));
  else
    snprintf(timeBuf, sizeof(timeBuf), "%dm", static_cast<int>(totalMin));
  snprintf(streakLBuf, sizeof(streakLBuf), "%d", longestStreak);

  const StatsWidgets::Tile tiles[4] = {
      {booksBuf, tr(STR_STAT_BOOKS_FINISHED), BookOpenIcon24, false},
      {daysBuf, tr(STR_STAT_DAYS_READ), CalendarIcon24, false},
      {timeBuf, tr(STR_STAT_TOTAL_TIME), ClockIcon24, false},
      {streakLBuf, tr(STR_STAT_LONGEST_STREAK), FlameIcon, true},
  };
  y += StatsWidgets::drawTileGrid(renderer, cardX, y, cardW, tiles);
  if (SETTINGS.showReadingSpeed) {
    // Under All languages only when no other language is read: the numbers cover Japanese and Chinese.
    const bool shown = code ? ReadingStatsStore::countsCharacters(code)
                            : readsOnlyCharLanguages && READING_STATS_STORE.getCharsRead(nullptr).chars > 0;
    if (shown) {
      y += StatsWidgets::drawReadingSpeed(renderer, cardX, y, cardW, READING_STATS_STORE.getCharsRead(code));
    }
  }
  y += 8;

  // ==================== CALENDAR ====================
  const StatsWidgets::MonthSource source{code, statsMonthStatus, statsDaysReadInMonth, statsMinutesOnDay};
  const auto best = READING_STATS_STORE.getBestDay(code);
  StatsWidgets::DayMarks marks;
  char bestNote[64];
  if (best.minutes > 0) {
    marks.bestYear = best.year;
    marks.bestMonth = best.month;
    marks.bestDay = best.day;
    formatBestDay(bestNote, sizeof(bestNote), best, today.year);
    marks.note = bestNote;
  }
  marks.selectedDay = selectedDay;
  y += StatsWidgets::drawMonthCalendar(renderer, cardX, y, cardW, calYear, calMonth, today, source, &monthNav, &marks);

  // ==================== REFRESH STATS ====================
  // A quiet text action: icon and small text, outlined only while focused.
  {
    constexpr int ICON = 24;
    constexpr int GAP = 8;
    constexpr int ROW_H = 44;
    y += 12;
    const char* label = tr(STR_REFRESH_STATS);
    const int rowW = ICON + GAP + renderer.getTextWidth(SMALL_FONT_ID, label);
    const int rx = cardX + (cardW - rowW) / 2;
    if (refreshFocused) {
      renderer.drawRoundedRect(rx - 16, y, rowW + 32, ROW_H, 2, StatsWidgets::CARD_RADIUS, true);
    }
    renderer.drawIcon(RefreshIcon24, rx, y + (ROW_H - ICON) / 2, ICON);
    renderer.drawText(SMALL_FONT_ID, rx + ICON + GAP, y + (ROW_H - renderer.getLineHeight(SMALL_FONT_ID)) / 2, label,
                      true);
    refreshRow = Rect{cardX, y, cardW, ROW_H};
    y += ROW_H;
  }

  // Compute max scroll: content bottom minus the visible area.
  const int contentEndY = y + 10;  // 10px bottom margin
  // Where the scrollable area really ends: the tab bar's top edge when it is drawn, otherwise the
  // old hint-band allowance. Reserving the smaller of the two left the last card (View details)
  // unable to scroll clear of the bar.
  const int visibleBottom = HomeTabBar::enabled() ? HomeTabBar::top(renderer) : renderer.getScreenHeight() - 50;
  const int visibleHeight = visibleBottom - headerBottom;
  tapTop = headerBottom + 8;  // where the content clip starts
  tapBottom = visibleBottom;
  // Under the header or the bar a tap must not reach it.
  if (refreshRow.y < headerBottom || refreshRow.y + refreshRow.height > visibleBottom) refreshRow = Rect{};
  maxScrollOffset = contentEndY - headerBottom - visibleHeight + scrollOffset;
  if (maxScrollOffset < 0) maxScrollOffset = 0;
  scrollPageHeight = visibleHeight;

  renderer.setClipRect(savedClip[0], savedClip[1], savedClip[2], savedClip[3]);

  if (HomeTabBar::enabled()) {
    HomeTabBar::draw(renderer, HomeTab::Stats, tabFocus);
  } else {
    // Hints name the months Left/Right land on.
    char prevBuf[16], nextBuf[16];
    uint16_t py = calYear, ny = calYear;
    uint8_t pm = calMonth, nm = calMonth;
    StatsWidgets::stepMonth(py, pm, -1);
    StatsWidgets::stepMonth(ny, nm, +1);
    const char* confirm = (refreshFocused || hasLanguageMenu()) ? tr(STR_SELECT) : "";
    const auto labels =
        mappedInput.mapLabels(tr(STR_BACK), confirm, StatsWidgets::monthAbbrev(pm, prevBuf, sizeof(prevBuf)),
                              StatsWidgets::monthAbbrev(nm, nextBuf, sizeof(nextBuf)));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  renderer.displayBuffer();
}
