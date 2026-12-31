#pragma once

#include <ArduinoJson.h>
#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <Epub/ParagraphIndent.h>
#include <Epub/ReaderRenderSpec.h>
#include <PersistableStore.h>
#include <SdCardFontRegistry.h>
#include <VectorFontSupport.h>

#include <cstdint>

#include "BoardFontSizes.h"
#include "util/HomeButtonInput.h"
#include "util/PowerButtonInput.h"
#include "util/SideButtonActions.h"
#include "util/TapZones.h"

class CrossPointSettings : public PersistableStore<CrossPointSettings> {
 private:
  // Private constructor for singleton
  CrossPointSettings() = default;

  friend class PersistableStore<CrossPointSettings>;

 public:
  enum SLEEP_SCREEN_MODE {
    DARK = 0,
    LIGHT = 1,
    CUSTOM = 2,
    COVER = 3,
    COVER_CUSTOM = 4,
    BLANK = 5,
    QUICK_RESUME = 6,
    // Upstream's name for what the fork called TRANSPARENT. Same slot 7, same meaning, so a
    // settings.json written before the merge still selects the overlay screen.
    TRANSPARENT_CUSTOM = 7,
    STATS = 8,
    // Upstream uses 8 for this; the fork's STATS already holds 8 in saved settings.
    COVER_TRANSPARENT = 9,
    SLEEP_SCREEN_MODE_COUNT
  };
  enum MINING_CARDS { MINING_SENTENCE_CARDS = 0, MINING_WORD_CARDS = 1, MINING_CARDS_COUNT };
  enum SLEEP_SCREEN_COVER_MODE { FIT = 0, CROP = 1, SLEEP_SCREEN_COVER_MODE_COUNT };
  enum SLEEP_SCREEN_COVER_FILTER {
    NO_FILTER = 0,
    BLACK_AND_WHITE = 1,
    INVERTED_BLACK_AND_WHITE = 2,
    SLEEP_SCREEN_COVER_FILTER_COUNT
  };
  enum STATUS_BAR_PROGRESS_BAR {
    BOOK_PROGRESS = 0,
    CHAPTER_PROGRESS = 1,
    HIDE_PROGRESS = 2,
    STATUS_BAR_PROGRESS_BAR_COUNT
  };
  enum STATUS_BAR_PROGRESS_BAR_THICKNESS {
    PROGRESS_BAR_THIN = 0,
    PROGRESS_BAR_NORMAL = 1,
    PROGRESS_BAR_THICK = 2,
    STATUS_BAR_PROGRESS_BAR_THICKNESS_COUNT
  };
  enum STATUS_BAR_TITLE { BOOK_TITLE = 0, CHAPTER_TITLE = 1, HIDE_TITLE = 2, STATUS_BAR_TITLE_COUNT };
  enum XTC_STATUS_BAR_MODE {
    XTC_STATUS_BAR_HIDE = 0,
    XTC_STATUS_BAR_BOTTOM = 1,
    XTC_STATUS_BAR_TOP = 2,
    XTC_STATUS_BAR_MODE_COUNT
  };

  enum STATUS_BAR_CLOCK_MODE {
    STATUS_BAR_CLOCK_HIDE = 0,
    STATUS_BAR_CLOCK_RIGHT = 1,
    STATUS_BAR_CLOCK_LEFT = 2,
    STATUS_BAR_CLOCK_MODE_COUNT
  };

  // Auto follows the timezone's baked DST rule; On/Off override it — the
  // escape hatch for a zone whose law changed before the firmware caught up.
  // Stored values: 0 and 1 were the old off/on switch.
  enum FURIGANA_MODE { FURIGANA_OFF = 0, FURIGANA_ALL = 1, FURIGANA_BOOK = 2, FURIGANA_MODE_COUNT };
  enum CLOCK_DST_MODE { CLOCK_DST_AUTO = 0, CLOCK_DST_ON = 1, CLOCK_DST_OFF = 2, CLOCK_DST_MODE_COUNT };

  enum ORIENTATION {
    PORTRAIT = 0,       // 480x800 logical coordinates (current default)
    LANDSCAPE_CW = 1,   // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    INVERTED = 2,       // 480x800 logical coordinates, inverted
    LANDSCAPE_CCW = 3,  // 800x480 logical coordinates, native panel orientation
    ORIENTATION_COUNT
  };

  // Front button hardware identifiers (for remapping)
  enum FRONT_BUTTON_HARDWARE {
    FRONT_HW_BACK = 0,
    FRONT_HW_CONFIRM = 1,
    FRONT_HW_LEFT = 2,
    FRONT_HW_RIGHT = 3,
    FRONT_BUTTON_HARDWARE_COUNT
  };

  // Per-button action for the X3/X4 edge side buttons. DEFAULT keeps the fixed
  // page-turn role (Up = previous page, Down = next page); any other value
  // replaces it on that physical button. Persisted by index: append only.
  enum SIDE_BUTTON_ACTION {
    SIDE_BTN_DEFAULT = 0,
    SIDE_BTN_SLEEP = 1,
    SIDE_BTN_PREV_PAGE = 2,
    SIDE_BTN_NEXT_PAGE = 3,
    SIDE_BTN_REFRESH = 4,
    SIDE_BTN_FOOTNOTES = 5,
    SIDE_BTN_WORD_LOOKUP = 6,
    SIDE_BTN_NONE = 7,
    SIDE_BTN_CREATE_CLIPPING = 8,
    SIDE_BTN_SYNC_STATS_CLOCK = 9,
    SIDE_BTN_SYNC_CLOCK = 10,
    SIDE_BTN_HOME = 11,
    SIDE_BTN_CONFIRM = 12,
    SIDE_BTN_SCREENSHOT = 13,
    SIDE_BUTTON_ACTION_COUNT
  };
  static_assert(static_cast<uint8_t>(SideButtonAction::Default) == SIDE_BTN_DEFAULT);
  static_assert(static_cast<uint8_t>(SideButtonAction::Sleep) == SIDE_BTN_SLEEP);
  static_assert(static_cast<uint8_t>(SideButtonAction::PrevPage) == SIDE_BTN_PREV_PAGE);
  static_assert(static_cast<uint8_t>(SideButtonAction::NextPage) == SIDE_BTN_NEXT_PAGE);
  static_assert(static_cast<uint8_t>(SideButtonAction::Refresh) == SIDE_BTN_REFRESH);
  static_assert(static_cast<uint8_t>(SideButtonAction::Footnotes) == SIDE_BTN_FOOTNOTES);
  static_assert(static_cast<uint8_t>(SideButtonAction::WordLookup) == SIDE_BTN_WORD_LOOKUP);
  static_assert(static_cast<uint8_t>(SideButtonAction::None) == SIDE_BTN_NONE);
  static_assert(static_cast<uint8_t>(SideButtonAction::CreateClipping) == SIDE_BTN_CREATE_CLIPPING);
  static_assert(static_cast<uint8_t>(SideButtonAction::SyncStatsClock) == SIDE_BTN_SYNC_STATS_CLOCK);
  static_assert(static_cast<uint8_t>(SideButtonAction::SyncClock) == SIDE_BTN_SYNC_CLOCK);
  static_assert(static_cast<uint8_t>(SideButtonAction::Home) == SIDE_BTN_HOME);
  static_assert(static_cast<uint8_t>(SideButtonAction::Confirm) == SIDE_BTN_CONFIRM);
  static_assert(static_cast<uint8_t>(SideButtonAction::Screenshot) == SIDE_BTN_SCREENSHOT);
  static_assert(static_cast<uint8_t>(SideButtonAction::Count) == SIDE_BUTTON_ACTION_COUNT);

  // Pre-1.5 single "Side Button Layout" setting, kept only so fromJson() can migrate a stored
  // value into the per-button actions. Not offered anywhere in the UI.
  enum LEGACY_SIDE_BUTTON_LAYOUT { LEGACY_PREV_NEXT = 0, LEGACY_NEXT_PREV = 1, LEGACY_SIDE_DISABLED = 2 };

  // Font family options (built-in fonts only; SD card fonts use sdFontFamilyName)
  enum FONT_FAMILY { NOTOSERIF = 0, FONT_FAMILY_COUNT };
  // Persisted IDs of families that moved to the SD card; fromJson() maps them to sdFontFamilyName.
  static constexpr uint8_t LEGACY_NOTOSANS = 1;
  static constexpr uint8_t LEGACY_OPENDYSLEXIC = 2;
  static constexpr uint8_t BUILTIN_FONT_COUNT = FONT_FAMILY_COUNT;
  // Reader font size is a point size, not an enum slot — see fontPointSize.
  // Legacy 1.4-and-earlier files stored a 0..3 SMALL/MEDIUM/LARGE/EXTRA_LARGE
  // slot; fromJson() folds that range up (see LEGACY_FONT_SIZE_MAX).
  static constexpr uint8_t LEGACY_FONT_SIZE_MAX = 3;
  static constexpr uint8_t DEFAULT_FONT_POINT_SIZE = scaledFontPointSize(14);
  // Line height as a percent of font size.
  enum LINE_COMPRESSION {
    LINE_SPACING_100 = 0,
    LINE_SPACING_110 = 1,
    LINE_SPACING_120 = 2,
    LINE_SPACING_130 = 3,
    LINE_SPACING_145 = 4,
    LINE_SPACING_160 = 5,
    LINE_SPACING_175 = 6,
    LINE_COMPRESSION_COUNT
  };
  enum PARAGRAPH_ALIGNMENT {
    JUSTIFIED = 0,
    LEFT_ALIGN = 1,
    CENTER_ALIGN = 2,
    RIGHT_ALIGN = 3,
    BOOK_STYLE = 4,
    PARAGRAPH_ALIGNMENT_COUNT
  };

  // Auto-sleep timeout options (in minutes)
  enum SLEEP_TIMEOUT {
    SLEEP_1_MIN = 0,
    SLEEP_5_MIN = 1,
    SLEEP_10_MIN = 2,
    SLEEP_15_MIN = 3,
    SLEEP_30_MIN = 4,
    SLEEP_TIMEOUT_COUNT
  };

  // E-ink refresh frequency (pages between full refreshes).
  enum REFRESH_FREQUENCY {
    REFRESH_1 = 0,
    REFRESH_5 = 1,
    REFRESH_10 = 2,
    REFRESH_15 = 3,
    REFRESH_30 = 4,
    REFRESH_NEVER = 5,
    REFRESH_FREQUENCY_COUNT
  };

  // Short power button press actions. Touch boards, and boards where power is not already
  // Confirm, also get PWR_CONFIRM; the latter also get PWR_BACK. Touch boards without a home
  // key also get the reader shortcuts (see SettingsList.h). Persisted by index: append only.
  enum SHORT_PWRBTN {
    IGNORE = 0,
    SLEEP = 1,
    PAGE_TURN = 2,
    FORCE_REFRESH = 3,
    FOOTNOTES = 4,
    WORD_LOOKUP = 5,
    // Appended after WORD_LOOKUP, not at 5 as upstream has it: this value is persisted by
    // index and Matcha already shipped WORD_LOOKUP there, so taking 5 would silently turn
    // every existing Word Lookup setting into Confirm.
    PWR_CONFIRM = 6,
    // Previous Page is appended at the end for the same reason: inserting it
    // beside PAGE_TURN would shift every stored index after it.
    PWR_PREV_PAGE = 7,
    // Save Clipping (upstream's 6) is appended after the fork's own entries, like the two above.
    CREATE_CLIPPING = 8,
    // Upstream's short-press shortcuts for touch boards without a Home key (Picco), appended
    // after the fork's own entries for the same reason.
    PWR_BOOKMARK = 9,
    PWR_SYNC = 10,
    PWR_READER_MENU = 11,
    PWR_SYNC_STATS_CLOCK = 12,
    PWR_SYNC_CLOCK = 13,
    // Upstream's 10: the X4 Pro double-click default, appended like the entries above.
    PWR_FRONTLIGHT = 14,
    PWR_HOME = 15,
    // Upstream's 11, which is PWR_READER_MENU here.
    PWR_BACK = 16,
    SHORT_PWRBTN_COUNT
  };

  // Long-press Confirm action while reading an EPUB. Persisted values are stable;
  // SettingsList maps them to the device-specific option list shown to the user.
  enum LONG_PRESS_MENU_FUNCTION {
    LP_MENU_KOSYNC = 0,
    LP_MENU_DISABLED = 1,
    LP_MENU_BOOKMARK = 2,
    LP_MENU_DICTIONARY = 3,
    LP_MENU_READER_MENU = 4,
    LP_MENU_CREATE_CLIPPING = 5,
    LP_MENU_FOOTNOTES = 6,
    LONG_PRESS_MENU_FUNCTION_COUNT
  };

  // Hide battery percentage
  enum HIDE_BATTERY_PERCENTAGE { HIDE_NEVER = 0, HIDE_READER = 1, HIDE_ALWAYS = 2, HIDE_BATTERY_PERCENTAGE_COUNT };

  // Page turn button long press behavior
  enum LONG_PRESS_BUTTON_BEHAVIOR {
    OFF = 0,
    CHAPTER_SKIP = 1,
    ORIENTATION_CHANGE = 2,
    LONG_PRESS_BUTTON_BEHAVIOR_COUNT
  };

  // UI Theme
  enum UI_THEME { CLASSIC = 0, LYRA = 1, LYRA_3_COVERS = 2, ROUNDEDRAFF = 3, COVER_GRID = 4 };

  // Image rendering in EPUB reader. IMAGES_DISPLAY_BW lays images out like
  // IMAGES_DISPLAY but draws them as a B/W dither, so image pages skip the
  // extra grayscale refresh.
  enum IMAGE_RENDERING {
    IMAGES_DISPLAY = 0,
    IMAGES_PLACEHOLDER = 1,
    IMAGES_SUPPRESS = 2,
    IMAGES_DISPLAY_BW = 3,
    IMAGE_RENDERING_COUNT
  };

  // How Select opens the reader menu: the classic full-screen list, or a toolbar
  // overlay (top/bottom bars with Contents / Text / More bottom-sheet panels)
  // painted over the page.
  enum READER_MENU_STYLE { READER_MENU_LIST = 0, READER_MENU_TOOLBAR = 1, READER_MENU_STYLE_COUNT };

  enum TILT_PAGE_TURN { TILT_OFF = 0, TILT_NORMAL = 1, TILT_NVERTED = 2, TILT_PAGE_TURN_COUNT };
  enum VIBRATION { VIBRATION_TOUCH = 0, VIBRATION_TOUCH_PAGE = 1, VIBRATION_OFF = 2 };
  uint8_t vibration = VIBRATION_OFF;
  enum HAPTIC_INTENSITY { HAPTIC_LOW = 0, HAPTIC_MEDIUM = 1, HAPTIC_HIGH = 2 };
  uint8_t hapticIntensity = HAPTIC_HIGH;

  enum TOUCH_READER_CONTROLS { TOUCH_READER_OFF = 0, TOUCH_READER_ON = 1, TOUCH_READER_CONTROLS_COUNT };

  // A horizontal swipe that turns the page. Inverted runs the other way, for right-to-left vertical text.
  enum PAGE_SWIPE { PAGE_SWIPE_OFF = 0, PAGE_SWIPE_ON = 1, PAGE_SWIPE_INVERTED = 2, PAGE_SWIPE_COUNT };

  // Reader taps live in the tap-zone grid (tapZones). Saves before it kept page
  // turns in "pageTurnGesture" / "previousPageGesture" (tap, swipe, inverted tap or swipe)
  // and the menu in "tapForReaderMenu"; fromJson migrates them.

  enum QUICK_RESUME_SLEEP_SCREEN {
    QUICK_RESUME_NEVER = 0,
    QUICK_RESUME_AFTER_TIMEOUT = 1,
    QUICK_RESUME_SLEEP_SCREEN_COUNT
  };

  // Which screen the Library entry opens. COVERS is this fork's grid of book covers
  // (CoverLibraryActivity); LIST is upstream's indexed title/author list
  // (LibraryListActivity), which the fork carries unchanged.
  enum LIBRARY_VIEW { LIBRARY_VIEW_COVERS = 0, LIBRARY_VIEW_LIST = 1, LIBRARY_VIEW_COUNT };

  // Sleep screen settings
  uint8_t sleepScreen = DARK;
  // Night mode: inverted output polarity, applied to every activity per
  // render by ActivityManager. The sleep screen opts out itself.
  uint8_t screenInverted = 0;
  // Per-language tabs on the Insights screen. Display only: stats are tracked per language either way.
  uint8_t showLanguageStats = 1;
  // Drops the Unknown tab: time on books with no language tag, which the sync account has no group for.
  uint8_t hideUnknownLanguages = 1;
  // Characters read and characters per hour in Insights and on the end-of-book ticket. Display only: they are
  // counted either way.
  uint8_t showReadingSpeed = 0;
  // Insights and the Stats sleep screen: 1 counts every device's reading on the sync account, 0 this
  // device's own. Display only: uploads always send this device's own days.
  uint8_t insightsAllDevices = 1;
  // When a reading day starts for Insights and the stats sync: midnight, or statsDayStartQuarter.
  // Minutes read before that time count towards the previous day.
  enum STATS_DAY_START { DAY_START_MIDNIGHT = 0, DAY_START_CUSTOM = 1 };
  static constexpr uint8_t QUARTER_HOURS_PER_DAY = 96;
  uint8_t statsDayStartMode = DAY_START_MIDNIGHT;
  uint8_t statsDayStartQuarter = 0;  // quarter-hours after midnight: 16 = 04:00
  // Sleep screen cover mode settings
  uint8_t sleepScreenCoverMode = FIT;
  // Sleep screen cover filter
  uint8_t sleepScreenCoverFilter = NO_FILTER;
  // Status bar settings
  uint8_t statusBarChapterPageCount = 1;
  uint8_t statusBarBookProgressPercentage = 1;
  uint8_t statusBarProgressBar = HIDE_PROGRESS;
  uint8_t statusBarProgressBarThickness = PROGRESS_BAR_NORMAL;
  uint8_t statusBarTitle = CHAPTER_TITLE;
  uint8_t statusBarBattery = 1;
  uint8_t xtcStatusBarMode = XTC_STATUS_BAR_HIDE;
  // Clock display in status bar (any board whose RTC probe succeeds)
  uint8_t statusBarClock = STATUS_BAR_CLOCK_HIDE;
  // Time left in the status bar, from the reading speed in this book (ReadingPace).
  enum STATUS_BAR_TIME_LEFT : uint8_t { TIME_LEFT_CHAPTER = 0, TIME_LEFT_BOOK = 1, TIME_LEFT_HIDE = 2 };
  uint8_t statusBarTimeLeft = TIME_LEFT_HIDE;
  // Characters read out of the chapter's or the book's total, in the status bar.
  enum STATUS_BAR_CHAR_COUNT : uint8_t { CHAR_COUNT_CHAPTER = 0, CHAR_COUNT_BOOK = 1, CHAR_COUNT_HIDE = 2 };
  uint8_t statusBarCharCount = CHAR_COUNT_HIDE;
  // LEGACY, kept for migration only: quarter-hour UTC offset biased by 48
  // (48 = UTC+0). Superseded by clockTimezone; read once by
  // timezones::activeIndex() when clockTimezone is unset.
  uint8_t clockUtcOffsetQ = 48;
  // Clock display format: 0 = 24-hour, 1 = 12-hour
  uint8_t clockFormat = 0;
  // Index into the timezone table (src/util/Timezones.cpp, append-only).
  // 255 = never chosen; falls back to the legacy UTC offset, then UTC.
  uint8_t clockTimezone = 255;
  // CLOCK_DST_MODE: follow the zone's DST rule, or force it on/off.
  uint8_t clockDst = CLOCK_DST_AUTO;
  // Show the clock opposite the battery in every header band that draws one.
  uint8_t clockShowInHeader = 0;
  // Set once an NTP sync succeeds. Used to skip re-syncing on every WiFi connect.
  // Resetting to 0 (e.g. via the web UI) forces a re-sync on next WiFi connect.
  uint8_t clockHasBeenSynced = 0;
  // Text rendering settings
  uint8_t extraParagraphSpacing = 1;
  uint8_t paragraphIndentSpaces = paragraph_indent::BOOK;
  static constexpr uint8_t WORD_SPACING_MIN = 50;
  static constexpr uint8_t WORD_SPACING_MAX = 200;
  static constexpr uint8_t WORD_SPACING_STEP = 25;
  uint8_t wordSpacing = 100;                              // percent of the font's space advance
  static constexpr uint8_t CHARACTER_SPACING_OFFSET = 2;  // stored 0..4 maps to -2..+2 px
  uint8_t characterSpacing = CHARACTER_SPACING_OFFSET;
  int8_t getCharacterSpacing() const { return static_cast<int8_t>(characterSpacing - CHARACTER_SPACING_OFFSET); }
  uint8_t textAntiAliasing = 1;
  // Short power button click behaviour
  uint8_t shortPwrBtn = IGNORE;
  // Power double click (see hasPowerDoubleClick()); Ignore disables the
  // single-click delay.
  uint8_t doublePwrBtn = defaultDoublePwrBtn();
  // Power + Side Up, a SIDE_BUTTON_ACTION. Sleep, Refresh and the syncs work on any screen; the
  // rest only in a book. Default is never offered: the combination has no built-in role.
  uint8_t powerUpAction = SIDE_BTN_NONE;
  // Power + Side Down. Defaults to screenshot to preserve existing behavior.
  uint8_t powerDownAction = SIDE_BTN_SCREENSHOT;
  uint8_t homeButtonTapAction = static_cast<uint8_t>(HomeButtonAction::Home);
  uint8_t homeButtonDoubleTapAction = static_cast<uint8_t>(HomeButtonAction::ToggleFrontlight);
  uint8_t homeButtonLongPressAction = static_cast<uint8_t>(HomeButtonAction::ReaderMenu);
  // Metalio E-Ink4-Plus side shortcut key (BOOT). Tap stays Confirm, as before it was configurable.
  uint8_t shortcutButtonTapAction = static_cast<uint8_t>(HomeButtonAction::Confirm);
  uint8_t shortcutButtonDoubleTapAction = static_cast<uint8_t>(HomeButtonAction::Ignore);
  uint8_t shortcutButtonLongPressAction = static_cast<uint8_t>(HomeButtonAction::Ignore);
  // EPUB reading orientation settings
  // 0 = portrait (default), 1 = landscape clockwise, 2 = inverted, 3 = landscape counter-clockwise
  uint8_t orientation = PORTRAIT;
  // Automatically rotate manga panels whose aspect ratio does not match the screen.
  uint8_t rotateMangaPanels = 1;
  // X3/X4 only (see SettingsList): Upper = BTN_UP, Lower = BTN_DOWN.
  uint8_t upperSideButtonAction = SIDE_BTN_DEFAULT;
  uint8_t lowerSideButtonAction = SIDE_BTN_DEFAULT;

  // Thin wrappers over util/SideButtonActions.h -- that header holds the only copy of the logic
  // (and is what the unit tests exercise); duplicating it here once let the two drift.
  uint8_t sideButtonActionForUp() const { return side_button::clampAction(upperSideButtonAction); }
  uint8_t sideButtonActionForDown() const { return side_button::clampAction(lowerSideButtonAction); }

  // Right-to-left page turning for vertical (tategaki) EPUBs and manga. Global, not one of the
  // settings ReaderBookSettings pins to a book: it lives in the Controls screen, which a book cannot
  // reach, so a per-book copy could never be changed once that book had prefs saved.
  uint8_t reversePageTurn = 0;
  // Whether Japanese (tategaki), Traditional Chinese (zhipai) and Simplified Chinese (zhipaiSimplified)
  // books open in vertical columns. A book's own choice overrides them. AUTOMATIC follows the book's declared page
  // order.
  enum VERTICAL_MODE : uint8_t { VERTICAL_AUTOMATIC = 0, VERTICAL_ON = 1, VERTICAL_OFF = 2, VERTICAL_MODE_COUNT };
  // Whether a book with no choice of its own opens vertically under `mode`. rtl: the book
  // declares right-to-left page order.
  static constexpr bool verticalFor(const uint8_t mode, const bool rtl) {
    return mode == VERTICAL_ON || (mode != VERTICAL_OFF && rtl);
  }
  uint8_t tategaki = VERTICAL_AUTOMATIC;
  uint8_t zhipai = VERTICAL_AUTOMATIC;
  uint8_t zhipaiSimplified = VERTICAL_AUTOMATIC;
  // Back on Home reopens the most recent book, and its hint says Resume. Off by default: Back is a
  // "go back" button everywhere else, which made the shortcut too easy to hit by accident.
  uint8_t homeBackResumes = 0;
  // Only boards whose front row carries a Back key under the screen's bottom-left hint: the X3,
  // the plain X4 and the X4 Classic. Elsewhere the setting is neither listed nor acted on.
  static bool homeBackResumesSupported() {
    const auto board = BoardConfig::ACTIVE.board;
    return board == BoardConfig::Board::XteinkX4 || board == BoardConfig::Board::XteinkX3 ||
           board == BoardConfig::Board::XteinkX3Uc8279 || board == BoardConfig::Board::XteinkX4Classic;
  }
  // Default ON: with it off, rotating the screen leaves every directional button pointing the way it
  // did in portrait, which reads as broken rather than as a preference. Saved settings keep whatever
  // they already store, so only new installs (and users who never touched it) see the change.
  uint8_t frontButtonFollowOrientation = 1;
  // Front button remap (logical -> hardware)
  // Used by MappedInputManager to translate logical buttons into physical front buttons.
  uint8_t frontButtonBack = FRONT_HW_BACK;
  uint8_t frontButtonConfirm = FRONT_HW_CONFIRM;
  uint8_t frontButtonLeft = FRONT_HW_LEFT;
  uint8_t frontButtonRight = FRONT_HW_RIGHT;
  // Reader font settings
  uint8_t fontFamily = NOTOSERIF;
  // Point size of the reader font. Only sizes the active family actually ships
  // are selectable; SdCardFontSystem::ensureLoaded() snaps this to the nearest
  // available size (and persists the snap) whenever the family changes.
  uint8_t fontPointSize = DEFAULT_FONT_POINT_SIZE;
  uint8_t lineSpacing = LINE_SPACING_120;
  // "Publisher Font" in the font pickers: draw a book in its own embedded fonts (@font-face), with
  // fontFamily/sdFontFamilyName where it has none. Per text profile, and per book like the font.
  uint8_t publisherFonts = 1;
  // Only boards with vector fonts can draw a book's own fonts; the others never offer the row.
  static constexpr bool bookFontAvailable() { return CROSSPOINT_VECTOR_FONTS != 0; }
  // "Gothic Text" of the Japanese profile: with the switch on, this card family (.ttf, .otf) draws sans-serif
  // text of Japanese books that no loaded book font covers. Otherwise the reading font draws it.
#if CROSSPOINT_VECTOR_FONTS
  uint8_t gothicFontEnabled = 0;
  char gothicFontFamilyName[SdCardFontRegistry::FAMILY_NAME_CAPACITY] = "";
#endif
  bool bookFontSelected() const { return bookFontAvailable() && publisherFonts != 0; }
  // Japanese/Chinese word lookup: a line under (horizontal) or beside (vertical) every word the
  // dictionary knows, while picking a word. Per text profile; the Latin value is never used.
  uint8_t lookupWordMarks = 0;
  // Japanese and Chinese: ruby (furigana, pinyin or zhuyin) over the text. FURIGANA_BOOK hides
  // the ruby the Matcha tools generated. A book's own on/off choice overrides it. Per text profile;
  // the Latin value is never used.
  uint8_t furigana = FURIGANA_ALL;
  // Furigana size: 0..3 = 40/50/60/70 % of the text (ruby::SIZE_SCALES), 50 % by default. A book's
  // own choice overrides it, as for furigana. Per text profile; the Latin value is never used.
  uint8_t furiganaSize = 1;
  // Text profiles: books in each script keep their own font, size and spacing. The live fields
  // (fontFamily, sdFontFamilyName, fontPointSize, lineSpacing, characterSpacing, wordSpacing) hold
  // the Latin profile; a book in another script swaps its profile in while it is open
  // (ReaderBookSettings), and Text Settings does the same while editing one from Settings.
  enum class TextProfileId : uint8_t { Latin, Japanese, TraditionalChinese, SimplifiedChinese, Korean, Count };
  // Defaults match the live fields', so a settings file that never loads leaves usable profiles.
  struct TextProfile {
    uint8_t fontPointSize = DEFAULT_FONT_POINT_SIZE;
    uint8_t lineSpacing = LINE_SPACING_120;
    uint8_t characterSpacing = CHARACTER_SPACING_OFFSET;
    uint8_t wordSpacing = 100;
    uint8_t fontFamily = NOTOSERIF;
    char sdFontFamilyName[32] = "";
    uint8_t publisherFonts = 1;   // see CrossPointSettings::publisherFonts
    uint8_t lookupWordMarks = 0;  // see CrossPointSettings::lookupWordMarks
    uint8_t furigana = 1;         // see CrossPointSettings::furigana
    uint8_t furiganaSize = 1;     // see CrossPointSettings::furiganaSize
    bool operator==(const TextProfile&) const = default;
  };
  TextProfile liveTextProfile() const;
  void setLiveTextProfile(const TextProfile& p);
  // The stored profile. Latin's lives in the live fields, or in the held copy while another
  // profile is swapped in.
  TextProfile textProfile(TextProfileId id) const;
  void setTextProfile(TextProfileId id, const TextProfile& p);
  // While another profile sits in the live fields, the Latin values wait here, and saveToFile()
  // writes them as the Latin settings instead of the swapped-in ones.
  // One swap at a time: a second hold would replace the real Latin values with a swapped-in profile.
  void holdLatinTextProfile(const TextProfile& latin);
  // Ends the hold and returns the Latin values for the live fields.
  TextProfile releaseLatinTextProfile() {
    latinIsHeld = false;
    return latinHeld;
  }
  // Profiles other than Latin, indexed by TextProfileId - 1.
  TextProfile scriptTextProfiles[static_cast<int>(TextProfileId::Count) - 1]{};
  TextProfile latinHeld{};
  bool latinIsHeld = false;
  uint8_t paragraphAlignment = JUSTIFIED;
  // Auto-sleep timeout setting (default 10 minutes). Legacy sleepTimeout enum values are migration-only.
  uint8_t sleepTimeoutMinutes = 10;
  // E-ink refresh frequency (default 15 pages)
  uint8_t refreshFrequency = REFRESH_15;
  uint8_t hyphenationEnabled = 0;

  // Reader screen margin settings
  static constexpr uint8_t SCREEN_MARGIN_MIN = 5;
  static constexpr uint8_t SCREEN_MARGIN_MAX = 40;
  static constexpr uint8_t SCREEN_MARGIN_STEP = 5;
  uint8_t screenMargin = SCREEN_MARGIN_MIN;
  // Honor the book's own horizontal CSS margins/padding (clamped per element).
  // Default ON: a book that insets a block -- an epigraph, a letter, a blockquote -- means it,
  // and dropping the inset renders it as ordinary body text. Turning this off is a preference
  // about a particular book's typography, so it belongs to the reader rather than to the
  // default. Exposed as "Book Side Margins" in Text Settings > Layout.
  uint8_t bookCssMargins = 1;
  // OPDS download destination folder ("" = SD root). Global; edited from the
  // OPDS server list. Persisted via a category-less SettingInfo::String in
  // SettingsList.h, so it stays out of the on-device Settings screen.
  char opdsDownloadFolder[64] = "";
  // On-disk filename format for OPDS downloads (0=Author-Title default, 1=Title-Author,
  // 2=Title, 3=server file name). See OpdsFilenameFormat. Persisted via a category-less SettingInfo::Enum,
  // edited from the OPDS server list; hidden from the on-device Settings screen.
  uint8_t opdsFilenameFormat = 0;
  // Hide battery percentage
  uint8_t hideBatteryPercentage = HIDE_NEVER;
  // Long-press page turn button behavior
  uint8_t longPressButtonBehavior = OFF;
  // Long-press Confirm function in EPUB reader (cycles through LONG_PRESS_MENU_FUNCTION values).
  // Defaults to Disabled so shortcut-based bookmark toggling remains opt-in.
  uint8_t longPressMenuFunction = LP_MENU_DISABLED;
  // UI Theme. Touch boards start on the cover grid: it is a tap-driven home (covers, a bottom
  // tab bar) and there is nothing to drive it with on a board that has only buttons, where Lyra
  // stays the default. Only the default -- a saved choice is never overridden.
  uint8_t uiTheme = BoardConfig::hasTouch() ? COVER_GRID : LYRA;
  // Sunlight fading compensation
  uint8_t fadingFix = 0;
  // The fading fix compensates the X4/X3 grayscale waveforms; other boards never get it.
  static bool fadingFixSupported() {
    const auto board = BoardConfig::ACTIVE.board;
    return board == BoardConfig::Board::XteinkX4 || board == BoardConfig::Board::XteinkX3 ||
           board == BoardConfig::Board::XteinkX3Uc8279;
  }
  // Use book's embedded CSS styles for EPUB rendering (1 = enabled, 0 = disabled)
  uint8_t embeddedStyle = 1;
  // Focus Reading - emphasizes the first part of words with bold
  uint8_t focusReadingEnabled = 0;
  // Reading Guidelines - draws a thin line under each line of body text, or beside each column
  uint8_t readingGuidelinesEnabled = 0;
  uint8_t readerMenuStyle = READER_MENU_LIST;
  // SD card font family name (empty = use built-in fontFamily)
  char sdFontFamilyName[32] = "";
#if CROSSPOINT_DESSEN_APPS
  // Absolute SD path of a dessen app to use as the home screen (empty = firmware home).
  char customHomeApp[256] = {0};
#endif
  // SD card font family to use for the whole UI (menus, home);
  // empty = the built-in UI font. Bound to the UI font slots at boot and on
  // change. Independent of the reader font above.
  char uiFontFamilyName[SdCardFontRegistry::FAMILY_NAME_CAPACITY] = "";
  // Fallback dictionary folder under /dictionaries (empty = no fallback).
  // Sized to DictionaryRegistry::MAX_NAME_BYTES (checked in SettingsList.h):
  // a UTF-8 folder name can take 2 or 3 bytes per character.
  char dictionaryName[128] = "";
  // Master switch for all SD-card plugin discovery/execution. New installs keep
  // this disabled; settings migration enables it when pre-existing plugin files
  // are found so a firmware update never silently disables an existing setup.
  uint8_t pluginsEnabled = 0;
  // Plugins tab in the Cover Grid theme's tab bar; only counts while pluginsEnabled is on.
  uint8_t pluginsInTabBar = 0;
  // User hid the Plugin Hub install row; cleared when plugins are turned back on.
  uint8_t pluginHubPromptHidden = 0;
  // Show hidden files/directories (starting with '.') in the file browser (0 = hidden, 1 = show)
  uint8_t showHiddenFiles = 0;
  // Show each file's extension at the end of its row in the file browser (0 = hide, 1 = show)
  uint8_t showFileExtensions = 1;
  // Show the title and author read from inside each book rather than its
  // filename. Users can disable this to make index rebuilds skip EPUB parsing.
  uint8_t libraryUseMetadata = 1;
  // Cover grid by default: it is the reason this fork keeps its own library screen.
  uint8_t libraryView = LIBRARY_VIEW_COVERS;
  // Library Recent tab lists only opened books, without the by-arrival list below them (0 = off, 1 = on)
  uint8_t libraryRecentOpenedOnly = 0;
  // Remove a book from the Recent Books list when its End-of-Book screen is reached (0 = off, 1 = on)
  uint8_t removeReadBooksFromRecents = 0;
  // Move epub to /Read/ folder on SD card when finished (0 = disabled, 1 = enabled)
  uint8_t moveFinishedToReadFolder = 0;
  // Short press Back goes to file browser instead of home (0 = disabled, 1 = enabled)
  uint8_t backShortToFileBrowser = 0;
  // Image rendering mode in EPUB reader
  uint8_t imageRendering = IMAGES_DISPLAY;
  // Tilt-based page turning (X3 only — requires QMI8658 IMU)
  uint8_t tiltPageTurn = TILT_OFF;
  // Master reader-touch toggle on boards with a touch controller.
  uint8_t touchReaderControls = TOUCH_READER_ON;
  // Horizontal swipes that turn the page in each direction (PAGE_SWIPE).
  uint8_t nextPageSwipe = PAGE_SWIPE_ON;
  uint8_t prevPageSwipe = PAGE_SWIPE_ON;
#if FREEINK_CAP_TOUCH
  // Reader tap-zone grid (tap_zones::Action per cell, row-major).
  tap_zones::Grid tapZones = tap_zones::DEFAULTS;
#endif
  // Word Lookup definition font: 8/12/14/16pt (Tiny/Small/Medium/Large; Small is the default).
  enum WORD_LOOKUP_FONT_SIZE {
    WORD_LOOKUP_FONT_TINY = 0,
    WORD_LOOKUP_FONT_SMALL,
    WORD_LOOKUP_FONT_MEDIUM,
    WORD_LOOKUP_FONT_LARGE,
    WORD_LOOKUP_FONT_SIZE_COUNT
  };
  uint8_t wordLookupFontSize = WORD_LOOKUP_FONT_SMALL;
  // Page translation's target language: an index into gemini::TARGET_LANGUAGES (0 = English).
  uint8_t translationTarget = 0;
  // Sentence mining: a word is saved once per sentence, or once in all (MINING_CARDS).
  uint8_t miningCards = MINING_SENTENCE_CARDS;
  // Append every successful dictionary lookup to /vocabulary.jsonl (default off).
  uint8_t vocabularyHistoryEnabled = 0;
  // Bottom-edge up-swipe opens the reader menu. Only surfaced on home-key
  // boards, where Home is the capacitive key and the bottom edge is free;
  // elsewhere it stays off.
  uint8_t menuSwipeUp = 0;
  // Frontlight quick-panel state. Category-less SettingsList entries persist
  // these without adding them to the regular Settings screen.
  uint8_t frontlightBrightness = 60;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  uint8_t frontlightWarmth = 75;  // 0 = cool .. 100 = warm; users found 50 too cool on the Plus
#else
  uint8_t frontlightWarmth = 50;  // 0 = cool .. 100 = warm
#endif
  uint8_t frontlightOn = 0;
  // Restore the saved on/off state after a normal boot or wake. Brightness and
  // warmth are always remembered even when this is disabled.
  uint8_t frontlightRestoreOnWake = 1;
  // Night light schedule (util/NightLight.h): when the light comes on with its night levels.
  enum NIGHT_LIGHT_MODE : uint8_t {
    NIGHT_LIGHT_OFF = 0,
    NIGHT_LIGHT_CUSTOM = 1,  // nightLightStart..nightLightEnd
    NIGHT_LIGHT_SUN = 2,     // sunset to sunrise in the clock's time zone
    NIGHT_LIGHT_MODE_COUNT
  };
  uint8_t nightLightMode = NIGHT_LIGHT_OFF;
  uint8_t nightLightStart = 40;  // half-hours after midnight: 20:00
  uint8_t nightLightEnd = 12;    // 06:00
  uint8_t nightLightBrightness = 30;
  uint8_t nightLightWarmth = 100;
  uint8_t nightLightSwitch = 0;  // also turn the light on at night start and off at its end
  // Slide along the left/right screen edge to set frontlight brightness/warmth.
  uint8_t edgeLightSwipes = 0;
  // What the slide switch controls (boards with one): frontlight on/off or
  // night mode. The switch's position is applied at boot and on each change.
  enum SLIDE_SWITCH_ACTION : uint8_t {
    SLIDE_SWITCH_FRONTLIGHT = 0,
    SLIDE_SWITCH_NIGHT_MODE = 1,
    SLIDE_SWITCH_TOUCH_CONTROLS = 2,
  };
  uint8_t slideSwitchAction = SLIDE_SWITCH_FRONTLIGHT;
  // Language setting (Language enum index, default 0 = EN)
  uint8_t language = 0;
  // Keyboard layouts the user can reach, using keyboard_layouts::ALL table bits.
  // 0 means "not configured", resolved to the UI language's layout plus English.
  // Any other value is an explicit choice and is used as-is: the language of the
  // books someone reads is not necessarily the language of their UI.
  // See keyboard_layouts:: for the bit assignment and the defaulting rules.
  uint16_t keyboardLayouts = 0;
  // Bluetooth page turner, saved under the keys lib/BlePageTurner reads and writes (BlePageTurnerJson.h).
  bleturner::Config ble;
  // Quick Resume: keep current content visible with moon icon instead of showing a static sleep screen.
  uint8_t quickResumeSleepScreen = QUICK_RESUME_NEVER;

  static constexpr uint8_t MIN_SLEEP_TIMEOUT_MINUTES = 1;
  static constexpr uint8_t SLEEP_TIMEOUT_NEVER_MINUTES = 31;
  static constexpr uint8_t MAX_SLEEP_TIMEOUT_MINUTES = SLEEP_TIMEOUT_NEVER_MINUTES;

  // Callback to resolve SD card font IDs. Set by SdCardFontSystem::begin().
  // Returns font ID or 0 if not found.
  using SdFontIdResolver = int (*)(void* ctx, const char* familyName, uint8_t fontSize);
  SdFontIdResolver sdFontIdResolver = nullptr;
  void* sdFontResolverCtx = nullptr;

  // Every board offers a power double-click action except those whose power
  // button is also Confirm.
  static bool hasPowerDoubleClick() {
    return BoardConfig::ACTIVE.inputStyle != BoardConfig::InputStyle::DigitalConfirmPowerHold;
  }
  // Frontlight toggle where it shipped enabled; off elsewhere, so a single
  // click has no double-click wait unless the user picks an action.
  static uint8_t defaultDoublePwrBtn() {
    return (BoardConfig::isX4Pro() || BoardConfig::isEegoA4()) ? PWR_FRONTLIGHT : IGNORE;
  }
  uint16_t getPowerButtonDuration() const {
    if (shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::SLEEP) return 10;
    // EEGO A4: the hold must last 400 ms longer.
    return PowerButtonInput::LONG_PRESS_MS + (BoardConfig::isEegoA4() ? 400 : 0);
  }
  int getReaderFontId() const;
  /// Built-in Noto Serif at the current reader size, used when a selected CJK-only
  /// family cannot render a Latin book.
  int getBuiltinSerifReaderFontId() const;
  /// Reader font id ignoring any SD selection: the built-in Noto Serif/Sans at the
  /// current size. Used as the Latin fallback when the selected SD family has no
  /// Latin glyphs and the book is not Japanese.
  int getBuiltinReaderFontId() const;

  // Drop the SD font selection and fall back to the built-in family, persisting the change.
  // The reader point size is deliberately left alone: which sizes a built-in row offers depends
  // on the JP companion installed on the card, which only SdCardFontSystem can see. It snaps the
  // size into that set on the next ensureLoaded(); until then getBuiltinReaderFontId() renders at
  // the nearest built-in size, so nothing draws at a size no face exists at.
  void clearSdFontFamily();

  // Resolved status-bar composition. Consumers read the spec; only settings
  // editors read the raw fields.
  //
  // Deliberately NOT built under storeMutex: every field it reads is a single
  // byte, so a concurrent settings write can never produce a corrupt value —
  // only a snapshot mixing pre- and post-change fields. That costs at most one
  // e-ink frame drawn with a mixed status bar, which self-corrects on the next
  // refresh. Locking here would instead put a mutex on the render path and
  // stall it behind the SD write inside saveToFile(). Don't add one back.
  struct StatusBarSpec {
    bool showChapterPageCount = false;
    bool showBookProgressPercent = false;
    uint8_t titleMode = HIDE_TITLE;  // STATUS_BAR_TITLE
    bool showBattery = false;
    bool showBatteryPercent = false;
    uint8_t clockMode = STATUS_BAR_CLOCK_HIDE;  // STATUS_BAR_CLOCK_MODE
    bool clock12h = false;
    uint8_t progressBarMode = HIDE_PROGRESS;  // STATUS_BAR_PROGRESS_BAR
    uint8_t progressBarHeightPx = 0;          // (thickness+1)*2; 0 when the bar is hidden
    uint8_t xtcMode = XTC_STATUS_BAR_HIDE;    // XTC_STATUS_BAR_MODE
    uint8_t timeLeftMode = TIME_LEFT_HIDE;    // STATUS_BAR_TIME_LEFT
    uint8_t charCountMode = CHAR_COUNT_HIDE;  // STATUS_BAR_CHAR_COUNT

    bool showsProgressBar() const { return progressBarMode != HIDE_PROGRESS; }
    bool showsTitle() const { return titleMode != HIDE_TITLE; }
    bool showsClock() const { return clockMode != STATUS_BAR_CLOCK_HIDE; }
    // Visibility of the text lane. Whether a clock can be read is the caller's
    // concern: pass halClock.hasTime(), or true for layout reservation.
    bool textLaneVisible(bool clockAvailable) const {
      return showChapterPageCount || showBookProgressPercent || timeLeftMode != TIME_LEFT_HIDE ||
             charCountMode != CHAR_COUNT_HIDE || showsTitle() || showBattery || (showsClock() && clockAvailable);
    }
  };
  StatusBarSpec statusBarSpec() const;

  // Resolved text-rendering configuration for the Epub layout engine. The
  // viewport is renderer/orientation-derived, so the caller supplies it —
  // passing it in keeps a spec from ever existing in a half-filled state.
  // Unlocked for the same reason as statusBarSpec(); see the note above.
  ReaderRenderSpec readerRenderSpec(uint16_t viewportWidth, uint16_t viewportHeight) const;

  static const char* getFilePath() { return "/.crosspoint/settings.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  static void validateFrontButtonMapping(CrossPointSettings& settings);
  static uint8_t sleepTimeoutEnumToMinutes(uint8_t legacyValue);

  float getReaderLineCompression() const;
  unsigned long getSleepTimeoutMs() const;
  int getRefreshFrequency() const;
};

// Helper macro to access settings
#define SETTINGS CrossPointSettings::getInstance()
