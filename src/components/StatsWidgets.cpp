#include "StatsWidgets.h"

#include <HalClock.h>
#include <I18n.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "CrossPointSettings.h"
#include "components/icons/dictionaryIcons.h"
#include "components/icons/flame.h"
#include "components/icons/stats_icons.h"
#include "fontIds.h"
#include "stats/StatsRecords.h"
#include "util/DateFormat.h"
#include "util/StatsDay.h"

namespace StatsWidgets {

Today getToday() {
  // Local time via the process TZ rule installed by timezones::applyToClock(): DST-aware
  // and following the zone chosen in Settings > System > Clock. localtime_r, not
  // localtime: the shared static buffer is unsafe with the render task also converting
  // time.
  const time_t now = time(nullptr);
  struct tm t = {};
  statsday::localDate(now, t);
  return {static_cast<uint16_t>(t.tm_year + 1900), static_cast<uint8_t>(t.tm_mon + 1), static_cast<uint8_t>(t.tm_mday),
          (t.tm_wday + 6) % 7};
}

int daysInMonth(const uint16_t y, const uint8_t m) { return statsrecords::daysInMonth(y, m); }

int firstDowOfMonth(const uint16_t y, const uint8_t m) {
  // Tomohiko Sakamoto's algorithm returns 0=Sun
  static constexpr int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  int yy = y;
  if (m < 3) yy--;
  const int dow = (yy + yy / 4 - yy / 100 + yy / 400 + t[m - 1] + 1) % 7;
  return (dow + 6) % 7;  // convert to ISO Mon=0
}

const char* monthName(const int month) {
  static constexpr StrId ids[] = {StrId::STR_MONTH_JAN, StrId::STR_MONTH_FEB, StrId::STR_MONTH_MAR,
                                  StrId::STR_MONTH_APR, StrId::STR_MONTH_MAY, StrId::STR_MONTH_JUN,
                                  StrId::STR_MONTH_JUL, StrId::STR_MONTH_AUG, StrId::STR_MONTH_SEP,
                                  StrId::STR_MONTH_OCT, StrId::STR_MONTH_NOV, StrId::STR_MONTH_DEC};
  return I18n::getInstance().get(ids[month - 1]);
}

const char* dayLabel(const int dow) {
  static constexpr StrId ids[] = {StrId::STR_DAY_MON, StrId::STR_DAY_TUE, StrId::STR_DAY_WED, StrId::STR_DAY_THU,
                                  StrId::STR_DAY_FRI, StrId::STR_DAY_SAT, StrId::STR_DAY_SUN};
  return I18n::getInstance().get(ids[dow]);
}

const char* monthAbbrev(const int month, char* out, const size_t outSize) {
  if (!out || outSize == 0) return "";  // outSize-1 below would wrap
  const char* full = monthName(month);
  // unsigned char*: `char` is signed here, and masking a sign-extended byte works only by luck.
  const auto* u = reinterpret_cast<const unsigned char*>(full);
  size_t bytes = 0, chars = 0;
  while (u[bytes] && chars < 3) {
    bytes++;  // then skip continuation bytes (10xxxxxx)
    while ((u[bytes] & 0xC0) == 0x80) bytes++;
    chars++;
  }
  if (bytes >= outSize) bytes = outSize - 1;
  memcpy(out, full, bytes);
  out[bytes] = '\0';
  return out;
}

void stepMonth(uint16_t& year, uint8_t& month, const int delta) {
  int m = static_cast<int>(month) + delta;
  while (m < 1) {
    m += 12;
    year--;
  }
  while (m > 12) {
    m -= 12;
    year++;
  }
  month = static_cast<uint8_t>(m);
}

namespace {
constexpr int TILE_PAD = 16;
constexpr int TILE_ICON = 24;

// Space above a tile's value, which is centred on the tile's icon.
int tileTopSpace(const GfxRenderer& renderer) {
  return TILE_PAD + (TILE_ICON - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
}

// Space below a tile's label.
int tileBottomSpace(const GfxRenderer& renderer) {
  return TILE_HEIGHT - tileTopSpace(renderer) - renderer.getLineHeight(UI_12_FONT_ID) - 2 -
         renderer.getLineHeight(SMALL_FONT_ID);
}

// Radius of a calendar day's circle: the text plus some air.
int dayRadius(const GfxRenderer& renderer) { return (renderer.getLineHeight(SMALL_FONT_ID) + 18) / 2; }

// Centre of weekday column i. The outer circles end at the card's padding, level with the month chevrons.
int dayColumnCenter(const GfxRenderer& renderer, const int x, const int w, const int i) {
  const int r = dayRadius(renderer);
  return x + CARD_PAD + r + i * (w - 2 * CARD_PAD - 2 * r) / 6;
}

// Filled circle of diameter 2r around the corner point (cx, cy). Measured at pixel centres, so the
// sides stay flat: fillRoundedRect() leaves a one-pixel bump on each at these sizes.
void fillDisc(const GfxRenderer& renderer, const int cx, const int cy, const int r, const bool black) {
  for (int row = 0; row < r; row++) {
    const float dy = row + 0.5f;
    const int half = static_cast<int>(std::lround(std::sqrt(r * r - dy * dy)));
    renderer.fillRect(cx - half, cy + row, 2 * half, 1, black);
    renderer.fillRect(cx - half, cy - 1 - row, 2 * half, 1, black);
  }
}

// The day of the month a tap lands on, or 0 outside the grid.
int dayAt(const MonthNav& nav, const int x, const int y) {
  if (nav.days == 0 || nav.rowH <= 0 || y < nav.gridTop) return 0;
  const int row = (y - nav.gridTop) / nav.rowH;
  if (row >= (nav.firstDow + nav.days + 6) / 7) return 0;
  // Nearest column, so the whole width between two circles is a target rather than the circles alone.
  const int pitch = nav.colSpan / 6;
  if (pitch <= 0 || x < nav.col0 - pitch / 2 || x > nav.col0 + nav.colSpan + pitch / 2) return 0;
  const int col = std::clamp((6 * (x - nav.col0) + nav.colSpan / 2) / nav.colSpan, 0, 6);
  const int d = row * 7 + col - nav.firstDow + 1;
  return d >= 1 && d <= nav.days ? d : 0;
}

// -1 or +1 when a tap lands on a month chevron, 0 elsewhere.
int monthStepAt(const MonthNav& nav, const int x, const int y) {
  const auto hit = [&](const Rect& r) { return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height; };
  if (nav.prev.width > 0 && hit(nav.prev)) return -1;
  if (nav.next.width > 0 && hit(nav.next)) return +1;
  return 0;
}

// "Dec 16 · 1h 12m"; the date alone without minutes (a day only the sync server knows was read).
void formatDayCaption(char* out, const size_t size, const uint16_t year, const uint8_t month, const uint8_t day,
                      const uint16_t minutes) {
  char abbrev[16];
  char date[32];
  formatDate(date, sizeof(date), tr(STR_DAY_MONTH_FORMAT), year, month, day,
             monthAbbrev(month, abbrev, sizeof(abbrev)));
  if (minutes == 0) {
    snprintf(out, size, "%s", date);
  } else if (minutes >= 60) {
    snprintf(out, size, "%s · %uh %um", date, minutes / 60u, minutes % 60u);
  } else {
    snprintf(out, size, "%s · %um", date, static_cast<unsigned>(minutes));
  }
}

}  // namespace

int drawStreakCard(const GfxRenderer& renderer, const int x, const int y, const int w, const int streak,
                   const uint16_t todayMinutes, const uint16_t weekMinutes, const bool weekDays[7],
                   const int todayDow) {
  const int iconSize = 32;
  const int smallLH = renderer.getLineHeight(SMALL_FONT_ID);
  const int circleSize = 24;
  const int streakH = CARD_PAD + iconSize + 4 + smallLH + 16 + smallLH + 8 + circleSize + CARD_PAD;

  renderer.drawRoundedRect(x, y, w, streakH, 2, CARD_RADIUS, true);

  char streakBuf[64];
  I18N.formatCount(streakBuf, sizeof(streakBuf), StrId::STR_STREAK_FORMAT, streak);
  const int streakTextW = renderer.getTextWidth(UI_12_FONT_ID, streakBuf, EpdFontFamily::BOLD);
  const int row1TotalW = iconSize + 8 + streakTextW;
  const int row1X = x + (w - row1TotalW) / 2;
  const int row1Y = y + CARD_PAD;
  renderer.drawIcon(FlameIcon, row1X, row1Y, iconSize);
  renderer.drawText(UI_12_FONT_ID, row1X + iconSize + 8, row1Y + (iconSize - renderer.getLineHeight(UI_12_FONT_ID)) / 2,
                    streakBuf, true, EpdFontFamily::BOLD);

  // One buffer: today's minutes, then the week's, or the week's alone when that is too wide.
  char line[152];
  bool withToday = false;
  if (todayMinutes > 0) {
    I18N.formatCount(line, sizeof(line), StrId::STR_TODAY_MINUTES_FORMAT, todayMinutes);
    const size_t used = strlen(line);
    const int sep = snprintf(line + used, sizeof(line) - used, " · ");
    if (sep > 0 && used + sep + 1 < sizeof(line)) {
      I18N.formatCount(line + used + sep, sizeof(line) - used - sep, StrId::STR_WEEK_MINUTES_READ_FORMAT, weekMinutes);
      withToday = strlen(line) + 1 < sizeof(line) && renderer.getTextWidth(SMALL_FONT_ID, line) <= w - 2 * CARD_PAD;
    }
  }
  if (!withToday) I18N.formatCount(line, sizeof(line), StrId::STR_WEEK_MINUTES_READ_FORMAT, weekMinutes);
  const int lineW = renderer.getTextWidth(SMALL_FONT_ID, line);
  const int row2Y = row1Y + iconSize + 4;
  renderer.drawText(SMALL_FONT_ID, x + (w - lineW) / 2, row2Y, line, true);

  const int sepY = row2Y + smallLH + 8;
  renderer.drawLine(x + CARD_PAD, sepY, x + w - CARD_PAD, sepY, true);

  const int labelsY = sepY + 12;
  const int circlesY = labelsY + smallLH + 6;
  for (int i = 0; i < 7; i++) {
    const int cx = dayColumnCenter(renderer, x, w, i);
    const bool isToday = (i == todayDow);
    const char* label = dayLabel(i);
    const int labelW =
        renderer.getTextWidth(SMALL_FONT_ID, label, isToday ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    renderer.drawText(SMALL_FONT_ID, cx - labelW / 2, labelsY, label, true,
                      isToday ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    renderer.drawIcon(weekDays[i] ? CircleCheckIcon : CircleEmptyIcon, cx - circleSize / 2, circlesY, circleSize);
  }
  return streakH;
}

int drawTileGrid(const GfxRenderer& renderer, const int x, const int y, const int w, const Tile* tiles,
                 const int count) {
  const int halfW = (w - CARD_GAP) / 2;

  for (int i = 0; i < count; i++) {
    const int col = i % 2;
    const int row = i / 2;
    const int cx = x + col * (halfW + CARD_GAP);
    const int cy = y + row * (TILE_HEIGHT + CARD_GAP);

    renderer.drawRoundedRect(cx, cy, halfW, TILE_HEIGHT, 2, CARD_RADIUS, true);

    if (tiles[i].bigIcon) {
      renderer.drawIcon(tiles[i].icon, cx + halfW - 32 - TILE_PAD + 4, cy + TILE_PAD - 2, 32);
    } else {
      renderer.drawIcon(tiles[i].icon, cx + halfW - TILE_ICON - TILE_PAD, cy + TILE_PAD, TILE_ICON);
    }

    const int valueY = cy + tileTopSpace(renderer);
    renderer.drawText(UI_12_FONT_ID, cx + 10, valueY, tiles[i].value, true, EpdFontFamily::BOLD);
    renderer.drawText(SMALL_FONT_ID, cx + 10, valueY + renderer.getLineHeight(UI_12_FONT_ID) + 2, tiles[i].label, true);
  }

  return (count + 1) / 2 * (TILE_HEIGHT + CARD_GAP);
}

int drawReadingSpeed(const GfxRenderer& renderer, const int x, const int y, const int w, const CharsRead& read) {
  char charsBuf[16];
  char speedBuf[16] = "–";
  CharsRead::format(charsBuf, sizeof(charsBuf), read.chars);
  if (const uint32_t perHour = read.perHour()) CharsRead::format(speedBuf, sizeof(speedBuf), perHour);
  const Tile tiles[2] = {
      {charsBuf, tr(STR_STAT_CHARS_READ), CharactersReadIcon, false},
      {speedBuf, tr(STR_STAT_CHARS_PER_HOUR), ReadingSpeedIcon, false},
  };
  return drawTileGrid(renderer, x, y, w, tiles, 2);
}

CalendarTap calendarTapAt(const MonthNav& nav, const MonthSource& source, const uint16_t year, const uint8_t month,
                          const uint8_t selectedDay, const int x, const int y) {
  CalendarTap tap;
  if (nav.days == 0) return tap;
  if ((tap.monthStep = monthStepAt(nav, x, y)) != 0) {
    tap.used = true;
    return tap;
  }
  const int d = dayAt(nav, x, y);
  if (d == 0) return tap;
  bool read[32] = {};
  source.monthStatus(source.ctx, year, month, read);
  tap.used = true;
  tap.day = read[d] && d != selectedDay ? static_cast<uint8_t>(d) : 0;
  return tap;
}

int drawMonthCalendar(const GfxRenderer& renderer, const int x, const int y, const int w, const uint16_t calYear,
                      const uint8_t calMonth, const Today& today, const MonthSource& source, MonthNav* navOut,
                      const DayMarks* marks) {
  const int smallLH = renderer.getLineHeight(SMALL_FONT_ID);
  const int dim = daysInMonth(calYear, calMonth);
  const int firstDow = firstDowOfMonth(calYear, calMonth);
  const int calRows = (firstDow + dim + 6) / 7;
  const int calTitleH = renderer.getLineHeight(UI_12_FONT_ID);
  const int calSubH = smallLH;
  const int circR = dayRadius(renderer);
  const int ringR = circR + 3;
  const int calRowH = 2 * ringR;
  // Same space above the title and below the last row of numbers as in the stat tiles, plus 4px at
  // the bottom so a circle there stays clear of the card edge.
  const int topSpace = tileTopSpace(renderer);
  const int bottomSpace = std::max(2, tileBottomSpace(renderer) + smallLH / 2 - ringR) + 4;
  const int calH = topSpace + calTitleH + calSubH + 20 + smallLH + 4 + calRows * calRowH + bottomSpace;

  renderer.drawRoundedRect(x, y, w, calH, 2, CARD_RADIUS, true);

  // Month/year header with chevrons
  char monthBuf[64];
  formatDate(monthBuf, sizeof(monthBuf), tr(STR_MONTH_YEAR_FORMAT), calYear, calMonth, 1, monthName(calMonth));
  const int monthW = renderer.getTextWidth(UI_12_FONT_ID, monthBuf, EpdFontFamily::BOLD);
  const int monthX = x + (w - monthW) / 2;
  const int monthY = y + topSpace;
  renderer.drawText(UI_12_FONT_ID, monthX, monthY, monthBuf, true, EpdFontFamily::BOLD);

  // Drawn twice, a pixel apart, to thicken a 1px line without a stroke-width API.
  const int chevCenterY = monthY + (calTitleH + calSubH) / 2;
  const int chevSz = 6;
  renderer.drawLine(x + CARD_PAD + chevSz, chevCenterY - chevSz, x + CARD_PAD, chevCenterY, true);
  renderer.drawLine(x + CARD_PAD, chevCenterY, x + CARD_PAD + chevSz, chevCenterY + chevSz, true);
  renderer.drawLine(x + CARD_PAD + chevSz + 1, chevCenterY - chevSz, x + CARD_PAD + 1, chevCenterY, true);
  renderer.drawLine(x + CARD_PAD + 1, chevCenterY, x + CARD_PAD + chevSz + 1, chevCenterY + chevSz, true);
  const int rChevX = x + w - CARD_PAD - chevSz;
  renderer.drawLine(rChevX, chevCenterY - chevSz, rChevX + chevSz, chevCenterY, true);
  renderer.drawLine(rChevX + chevSz, chevCenterY, rChevX, chevCenterY + chevSz, true);
  renderer.drawLine(rChevX - 1, chevCenterY - chevSz, rChevX + chevSz - 1, chevCenterY, true);
  renderer.drawLine(rChevX + chevSz - 1, chevCenterY, rChevX - 1, chevCenterY + chevSz, true);

  if (navOut) {
    // Centred on each glyph rather than hugging it: the chevron is 6px wide, which no finger can
    // hit reliably. Clamped to the card so the left target cannot start off-screen at x=0.
    constexpr int half = MONTH_CHEVRON_TOUCH_SIZE / 2;
    const int leftCx = x + CARD_PAD + chevSz / 2;
    const int rightCx = rChevX + chevSz / 2;
    const int top = chevCenterY - half;
    const int leftX = std::max(x, leftCx - half);
    const int rightX = std::min(x + w - MONTH_CHEVRON_TOUCH_SIZE, rightCx - half);
    navOut->prev = Rect{leftX, top, MONTH_CHEVRON_TOUCH_SIZE, MONTH_CHEVRON_TOUCH_SIZE};
    navOut->next = Rect{rightX, top, MONTH_CHEVRON_TOUCH_SIZE, MONTH_CHEVRON_TOUCH_SIZE};
  }

  // Days read count
  const int daysReadMonth = source.daysReadInMonth(source.ctx, calYear, calMonth);
  char caption[120];
  I18N.formatCount(caption, sizeof(caption), StrId::STR_DAYS_READ_IN_MONTH_FORMAT, daysReadMonth);
  if (marks && marks->selectedDay >= 1 && marks->selectedDay <= dim) {
    formatDayCaption(caption, sizeof(caption), calYear, calMonth, marks->selectedDay,
                     source.minutesOnDay(source.ctx, calYear, calMonth, marks->selectedDay));
  } else if (marks && marks->note) {
    const size_t daysLen = strlen(caption);
    const int n = snprintf(caption + daysLen, sizeof(caption) - daysLen, " · %s", marks->note);
    // Clear of the chevrons on both sides; otherwise the days-read count alone.
    if (n <= 0 || daysLen + n >= sizeof(caption) ||
        renderer.getTextWidth(SMALL_FONT_ID, caption) > w - 2 * (CARD_PAD + chevSz + 10)) {
      caption[daysLen] = '\0';
    }
  }
  const int drW = renderer.getTextWidth(SMALL_FONT_ID, caption);
  renderer.drawText(SMALL_FONT_ID, x + (w - drW) / 2, monthY + calTitleH + 2, caption, true);

  // Day-of-week headers
  const int headerY = monthY + calTitleH + calSubH + 20;
  for (int i = 0; i < 7; i++) {
    const int cx = dayColumnCenter(renderer, x, w, i);
    const char* label = dayLabel(i);
    const int lw = renderer.getTextWidth(SMALL_FONT_ID, label);
    renderer.drawText(SMALL_FONT_ID, cx - lw / 2, headerY, label, true);
  }

  // Calendar grid
  bool monthStatus[32] = {};
  source.monthStatus(source.ctx, calYear, calMonth, monthStatus);
  const int gridY = headerY + smallLH + 4;
  if (navOut) {
    navOut->col0 = dayColumnCenter(renderer, x, w, 0);
    navOut->colSpan = dayColumnCenter(renderer, x, w, 6) - navOut->col0;
    navOut->gridTop = gridY;
    navOut->rowH = calRowH;
    navOut->firstDow = firstDow;
    navOut->days = dim;
  }

  for (int d = 1; d <= dim; d++) {
    const int pos = firstDow + d - 1;
    const int col = pos % 7;
    const int row = pos / 7;
    const int cx = dayColumnCenter(renderer, x, w, col);
    const int cy = gridY + row * calRowH + calRowH / 2;

    char dayBuf[4];
    snprintf(dayBuf, sizeof(dayBuf), "%d", d);
    const int dy = cy - smallLH / 2;

    const bool isToday = (calYear == today.year && calMonth == today.month && d == today.day);
    const auto style = monthStatus[d] || isToday ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const int dw = renderer.getTextWidth(SMALL_FONT_ID, dayBuf, style);

    if (marks) {
      const bool finish = calYear == marks->finishYear && calMonth == marks->finishMonth && d == marks->finishDay;
      const bool best = calYear == marks->bestYear && calMonth == marks->bestMonth && d == marks->bestDay;
      if (finish || best) {
        fillDisc(renderer, cx, cy, ringR, true);
        fillDisc(renderer, cx, cy, ringR - 2, false);
      } else if (calYear == marks->startYear && calMonth == marks->startMonth && d == marks->startDay) {
        // Dotted, so the start reads lighter than the finish.
        for (int deg = 0; deg < 360; deg += 20) {
          const float a = static_cast<float>(deg) * 3.14159265f / 180.0f;
          const int px = cx + static_cast<int>(std::lround(ringR * std::cos(a)));
          const int py = cy + static_cast<int>(std::lround(ringR * std::sin(a)));
          renderer.fillRect(px, py, 2, 2, true);
        }
      }
    }

    const bool selected = marks && d == marks->selectedDay;
    if (selected) {
      // A thick outline, white inside. It covers a finish, best-day or start ring.
      fillDisc(renderer, cx, cy, ringR, true);
      fillDisc(renderer, cx, cy, ringR - 5, false);
    } else if (monthStatus[d]) {
      fillDisc(renderer, cx, cy, circR, true);
    } else if (isToday) {
      fillDisc(renderer, cx, cy, circR, true);
      fillDisc(renderer, cx, cy, circR - 1, false);
    }
    renderer.drawText(SMALL_FONT_ID, cx - dw / 2, dy, dayBuf, !monthStatus[d] || selected, style);
  }

  return calH;
}

}  // namespace StatsWidgets
