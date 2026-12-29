#pragma once
#include <GfxRenderer.h>

#include <cstdint>

#include "stats/CharsRead.h"
#include "themes/BaseTheme.h"  // Rect

// Cards shared by the Insights, per-book and per-language stats screens.
// Free functions over a renderer: nothing to allocate, nothing to keep alive.
namespace StatsWidgets {

// Shared so the screens line up pixel for pixel.
constexpr int CARD_PAD = 16;
constexpr int CARD_RADIUS = 12;
constexpr int CARD_GAP = 10;
constexpr int TILE_HEIGHT = 80;
// Hold Back this long to go home instead of one step back. Matches ReaderUtils::GO_HOME_MS.
constexpr unsigned long HOME_HOLD_MS = 1000;

struct Today {
  uint16_t year;
  uint8_t month, day;
  int dow;  // 0=Mon..6=Sun (ISO)
};

// Local-midnight day boundary, matching how the readers record stats.
Today getToday();

int daysInMonth(uint16_t y, uint8_t m);
// Day of week for the 1st of a month (0=Mon..6=Sun ISO).
int firstDowOfMonth(uint16_t y, uint8_t m);
// Resolved at call time: tr() reads the I18N singleton, which is not ready at static init.
const char* monthName(int month);
const char* dayLabel(int dow);

// Month name cut to 3 CODE POINTS for a button hint ("January" -> "Jan"). Code points, not
// bytes: a byte-wise cut splits Cyrillic and Japanese mid-character. Shorter names pass through.
// Done at runtime rather than as 12 more strings per language (384 translations).
const char* monthAbbrev(int month, char* out, size_t outSize);

void stepMonth(uint16_t& year, uint8_t& month, int delta);

// Flame + streak, minutes today and this week, Mon-Sun read/not-read row. Returns height consumed.
// Today's minutes are left out while zero, or when the line would not fit.
int drawStreakCard(const GfxRenderer& renderer, int x, int y, int w, int streak, uint16_t todayMinutes,
                   uint16_t weekMinutes, const bool weekDays[7], int todayDow);

struct Tile {
  const char* value;
  const char* label;
  const uint8_t* icon;
  bool bigIcon;  // flame is 32px and offset differently from the 24px set
};

// Two-column grid, `count` tiles filled row by row. Returns height consumed.
int drawTileGrid(const GfxRenderer& renderer, int x, int y, int w, const Tile* tiles, int count = 4);

// The characters read and characters per hour tiles. Returns height consumed, like drawTileGrid().
int drawReadingSpeed(const GfxRenderer& renderer, int x, int y, int w, const CharsRead& read);

// Day data source. Function pointers, not std::function or a virtual: called from render(),
// and the two stores share no base class.
struct MonthSource {
  const void* ctx;
  void (*monthStatus)(const void* ctx, uint16_t year, uint8_t month, bool out[32]);
  int (*daysReadInMonth)(const void* ctx, uint16_t year, uint8_t month);
  // Minutes read on a day, for a selected day's caption.
  uint16_t (*minutesOnDay)(const void* ctx, uint16_t year, uint8_t month, uint8_t day);
};

// Tap targets for the two month chevrons and the day grid, filled in by drawMonthCalendar for
// callers that route touch. The chevrons themselves are 6px glyphs, far under a finger; these are
// padded out to MONTH_CHEVRON_TOUCH_SIZE around each one. Left zeroed when the caller passes no
// out-parameter.
constexpr int MONTH_CHEVRON_TOUCH_SIZE = 44;
struct MonthNav {
  // Braced defaults, not bare members: Rect's constructor is explicit, so a MonthNav{} would
  // otherwise fail to copy-initialise them.
  Rect prev{};
  Rect next{};
  // Day grid: column 0's centre, the span to column 6's centre, the top of the first row, the row
  // height, the first day's column and the days in the month. Read through calendarTapAt().
  int col0 = 0;
  int colSpan = 0;
  int gridTop = 0;
  int rowH = 0;
  int firstDow = 0;
  int days = 0;
};

// What a tap on the calendar does. monthStep: -1 or +1 on a chevron. Otherwise, on a day, `day` is the new
// selection: a reading day toggles, any other day clears it. `used` is false outside both.
struct CalendarTap {
  bool used = false;
  int monthStep = 0;
  uint8_t day = 0;
};
CalendarTap calendarTapAt(const MonthNav& nav, const MonthSource& source, uint16_t year, uint8_t month,
                          uint8_t selectedDay, int x, int y);

// Days marked on a calendar: a book's first reading day (dotted ring) and finish day (ring), or the best
// reading day (ring). A zero year leaves a mark out. `note` follows the days-read line when it fits.
struct DayMarks {
  uint16_t startYear = 0;
  uint8_t startMonth = 0, startDay = 0;
  uint16_t finishYear = 0;
  uint8_t finishMonth = 0, finishDay = 0;
  uint16_t bestYear = 0;
  uint8_t bestMonth = 0, bestDay = 0;
  const char* note = nullptr;
  // A day of the drawn month picked by a tap: drawn as a thick outline, and its date and minutes replace the days-read
  // line.
  uint8_t selectedDay = 0;
};

// Month card: title with chevrons, subtitle, weekday headers, grid. Returns height consumed.
// `today` is outlined when it falls in the drawn month. Pass `navOut` to receive the chevron tap
// targets; the geometry is only known here, and re-deriving it in each caller would drift.
int drawMonthCalendar(const GfxRenderer& renderer, int x, int y, int w, uint16_t calYear, uint8_t calMonth,
                      const Today& today, const MonthSource& source, MonthNav* navOut = nullptr,
                      const DayMarks* marks = nullptr);

}  // namespace StatsWidgets
