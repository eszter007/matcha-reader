#include "BookStatsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>
#include <tuple>

#include "BookActivity.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "components/StatsWidgets.h"
#include "components/UITheme.h"
#include "components/icons/dictionaryIcons.h"
#include "components/icons/stats_icons.h"
#include "fontIds.h"
#include "stats/StatsSync.h"
#include "util/DateFormat.h"

namespace {
// Adapters that let StatsWidgets read a BookStats without knowing the type.
void bookMonthStatus(const void* ctx, const uint16_t year, const uint8_t month, bool out[32]) {
  static_cast<const BookStats*>(ctx)->getMonthStatus(year, month, out);
}
int bookDaysReadInMonth(const void* ctx, const uint16_t year, const uint8_t month) {
  return static_cast<const BookStats*>(ctx)->getDaysReadInMonth(year, month);
}

// "3h" past an hour, "45m" below, matching the Insights total-time tile.
void formatMinutes(char* buf, const size_t size, const uint32_t minutes) {
  if (minutes >= 60) {
    snprintf(buf, size, "%dh", static_cast<int>(minutes / 60));
  } else {
    snprintf(buf, size, "%dm", static_cast<int>(minutes));
  }
}

uint16_t bookMinutesOnDay(const void* ctx, const uint16_t year, const uint8_t month, const uint8_t day) {
  const auto& days = static_cast<const BookStats*>(ctx)->getDays();
  const auto it = std::find_if(days.begin(), days.end(),
                               [&](const BookDay& d) { return d.year == year && d.month == month && d.day == day; });
  return it != days.end() ? it->minutes : 0;
}
}  // namespace

void BookStatsActivity::onEnter() {
  Activity::onEnter();
  historyUnreadable = !stats.load(bookPath.c_str(), /*withServerCopy=*/true);
  // As Insights shows it: with "All devices" on, every device's history of the book. Never saved.
  if (!historyUnreadable && statsSync::insightsAccountKey() != 0) {
    bookactivity::Book everyDevice;
    std::vector<BookDay> otherDays;
    if (bookactivity::find(bookPath, everyDevice, otherDays)) stats.showEveryDevice(everyDevice.started, otherDays);
  }
  // A title with a rare kanji or Chinese characters needs the SD companion.
  sdFontSystem.addUiCjkNeededFor(renderer, bookTitle.c_str());
  const StatsWidgets::Today today = StatsWidgets::getToday();
  calYear = today.year;
  calMonth = today.month;
  requestUpdate();
}

void BookStatsActivity::onExit() { Activity::onExit(); }

void BookStatsActivity::loop() {
  // Tap steps back, hold goes home, as on the other two stats screens.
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
  if (handleCalendarTap()) return;
  if (mappedInput.wasReleased(MappedInputManager::Button::ScreenLeft)) stepMonth(-1);
  if (mappedInput.wasReleased(MappedInputManager::Button::ScreenRight)) stepMonth(+1);
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenDown}, [this] {
    if (scrollOffset < maxScrollOffset) {
      scrollOffset = std::min(scrollOffset + 40, maxScrollOffset);
      requestUpdate();
    }
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenUp}, [this] {
    if (scrollOffset > 0) {
      scrollOffset = std::max(scrollOffset - 40, 0);
      requestUpdate();
    }
  });
}

void BookStatsActivity::stepMonth(const int delta) {
  // Cleared first, so a frame drawn in between is less likely to mark the day in the new month.
  selectedDay = 0;
  StatsWidgets::stepMonth(calYear, calMonth, delta);
  requestUpdate();
}

bool BookStatsActivity::handleCalendarTap() {
  int tx = 0;
  int ty = 0;
  // Under the header the calendar is scrolled out of sight.
  if (!mappedInput.wasScreenTapped(tx, ty) || ty < tapTop) return false;
  const StatsWidgets::MonthSource source{&stats, bookMonthStatus, bookDaysReadInMonth, bookMinutesOnDay};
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

void BookStatsActivity::render(RenderLock&&) {
  renderer.clearScreen();

  auto& theme = UITheme::getInstance();
  auto metrics = theme.getMetrics();
  Rect screen = theme.getScreenSafeArea(renderer, true, false);

  // The header sits where every other screen draws it, ignoring the bezel inset.
  const int headerLineY = metrics.topPadding + metrics.headerHeight - 3;
  const int headerBottom = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentTop = headerBottom - scrollOffset;
  tapTop = headerBottom;

  const int cardMargin = 20 - UITheme::sideMarginTrim();
  const int cardX = screen.x + cardMargin;
  const int cardW = screen.width - 2 * cardMargin;

  StatsWidgets::Today today = StatsWidgets::getToday();
  int y = contentTop + 8;
  char dateLine[64] = {};

  // Four zeroes and a blank calendar read as a bug; say there is nothing yet instead.
  if (historyUnreadable || (stats.getSessions() == 0 && stats.getDaysRead() == 0)) {
    const char* msg = historyUnreadable ? tr(STR_READING_HISTORY_UNREADABLE) : tr(STR_NO_READING_STATS_YET);
    const int mw = renderer.getTextWidth(SMALL_FONT_ID, msg);
    renderer.drawText(SMALL_FONT_ID, cardX + (cardW - mw) / 2, y + 40, msg, true);
    maxScrollOffset = 0;
    monthNav = {};
  } else {
    char sessionsBuf[16], timeBuf[16], avgBuf[16], daysBuf[16], lookupsBuf[16], sentencesBuf[16];
    snprintf(sessionsBuf, sizeof(sessionsBuf), "%lu", static_cast<unsigned long>(stats.getSessions()));
    formatMinutes(timeBuf, sizeof(timeBuf), stats.getTotalMinutes());
    formatMinutes(avgBuf, sizeof(avgBuf), stats.getAverageSessionMinutes());
    snprintf(daysBuf, sizeof(daysBuf), "%d", stats.getDaysRead());
    snprintf(lookupsBuf, sizeof(lookupsBuf), "%lu", static_cast<unsigned long>(stats.getLookups()));
    snprintf(sentencesBuf, sizeof(sentencesBuf), "%lu", static_cast<unsigned long>(stats.getSentencesSaved()));

    const StatsWidgets::Tile tiles[6] = {
        {sessionsBuf, tr(STR_STAT_SESSIONS), BookOpenIcon24, false},
        {timeBuf, tr(STR_STAT_TOTAL_TIME), ClockIcon24, false},
        {avgBuf, tr(STR_STAT_AVG_SESSION), ChartBarIcon, true},
        {daysBuf, tr(STR_STAT_DAYS_READ), CalendarIcon24, false},
        {lookupsBuf, tr(STR_STAT_LOOKUPS), DictLookupIcon, false},
        {sentencesBuf, tr(STR_STAT_SENTENCES), DictAddCardIcon, false},
    };
    // The first reading day and, once stored, the finish day: in the header and as rings on the
    // calendar.
    StatsWidgets::DayMarks marks;
    if (!stats.getDays().empty()) {
      const BookDay& first = stats.getDays().front();
      const bool finished = stats.getFinishDay(marks.finishYear, marks.finishMonth, marks.finishDay);
      // A finish stored before any minute was recorded can precede the first reading day; the start
      // is then unknown rather than shown after the finish.
      const bool startKnown = !finished || std::tie(first.year, first.month, first.day) <=
                                               std::tie(marks.finishYear, marks.finishMonth, marks.finishDay);
      char start[24] = {};
      if (startKnown) {
        marks.startYear = first.year;
        marks.startMonth = first.month;
        marks.startDay = first.day;
        formatDate(start, sizeof(start), tr(STR_DATE_FORMAT), first.year, first.month, first.day);
      }
      if (finished) {
        char finish[24];
        formatDate(finish, sizeof(finish), tr(STR_DATE_FORMAT), marks.finishYear, marks.finishMonth, marks.finishDay);
        snprintf(dateLine, sizeof(dateLine), startKnown ? "%s – %s" : "%s%s", start, finish);
      } else {
        snprintf(dateLine, sizeof(dateLine), tr(STR_STAT_SINCE_FORMAT), start);
      }
      // A finished book's calendar is history: no "today" outline on it.
      if (finished) today = StatsWidgets::Today{};
    }

    y += StatsWidgets::drawTileGrid(renderer, cardX, y, cardW, tiles, 6);
    if (SETTINGS.showReadingSpeed && stats.getCharsRead().chars > 0) {
      y += StatsWidgets::drawReadingSpeed(renderer, cardX, y, cardW, stats.getCharsRead());
    }
    y += 8;

    marks.selectedDay = selectedDay;

    const StatsWidgets::MonthSource source{&stats, bookMonthStatus, bookDaysReadInMonth, bookMinutesOnDay};
    y +=
        StatsWidgets::drawMonthCalendar(renderer, cardX, y, cardW, calYear, calMonth, today, source, &monthNav, &marks);

    // Content bottom minus the visible band, leaving room for the button hints.
    const int contentEndY = y + 10;
    const int visibleHeight = renderer.getScreenHeight() - headerBottom - 50;
    maxScrollOffset = std::max(0, contentEndY - headerBottom - visibleHeight + scrollOffset);
  }

  // Header last, over the scrolled content, so text cannot bleed through.
  renderer.fillRect(0, 0, renderer.getScreenWidth(), headerLineY, false);
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 bookTitle.c_str(), dateLine[0] ? dateLine : nullptr);

  // Hints name the months Left/Right land on, as on the other two stats screens.
  char prevBuf[16], nextBuf[16];
  uint16_t py = calYear, ny = calYear;
  uint8_t pm = calMonth, nm = calMonth;
  StatsWidgets::stepMonth(py, pm, -1);
  StatsWidgets::stepMonth(ny, nm, +1);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", StatsWidgets::monthAbbrev(pm, prevBuf, sizeof(prevBuf)),
                                            StatsWidgets::monthAbbrev(nm, nextBuf, sizeof(nextBuf)));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer();
}

void BookStatsActivity::openFor(Activity& host, GfxRenderer& renderer, MappedInputManager& mappedInput,
                                std::string path, std::string title, ActivityResultHandler onDone) {
  auto activity = makeUniqueNoThrow<BookStatsActivity>(renderer, mappedInput, std::move(path), std::move(title));
  if (!activity) {
    LOG_ERR("BST", "OOM: book stats activity");
    return;
  }
  host.startActivityForResult(std::move(activity), std::move(onDone));
}
