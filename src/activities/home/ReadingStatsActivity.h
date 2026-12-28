#pragma once
#include <optional>
#include <string>
#include <vector>

#include "ReadingStatsStore.h"
#include "activities/Activity.h"
#include "components/OptionPopup.h"
#include "components/StatsWidgets.h"
#include "components/TabRing.h"
#include "components/themes/BaseTheme.h"
#include "util/ButtonNavigator.h"

class ReadingStatsActivity final : public Activity, public TabRing::Host {
  ButtonNavigator buttonNavigator;
  // The language menu the header title opens.
  OptionPopup languageMenu;
  // Swallows the release that ends a long Back press, so going home does not also finish().
  bool backLongPressFired = false;
  int scrollOffset = 0;
  int maxScrollOffset = 0;
  // One swipe's worth of scroll, in px. render() owns it because the visible
  // height is only known once the header and button hints have been measured;
  // it stays 0 until the first frame, which is also when maxScrollOffset is
  // still 0, so an early swipe is a no-op either way.
  int scrollPageHeight = 0;
  // Tap targets for the calendar's month chevrons. Month stepping is bound to
  // ScreenLeft/ScreenRight, which resolve to FRONT buttons -- keys a touch board
  // does not have, so the arrows were decoration there and only the current month
  // could be viewed. Recomputed every render.
  StatsWidgets::MonthNav monthNav{};
  // Calendar month navigation
  uint16_t calYear = 0;
  uint8_t calMonth = 1;
  // Day of calMonth whose reading time the calendar shows; 0 for none.
  uint8_t selectedDay = 0;
  // The band between the header and the tab bar, where calendar taps count. Recomputed every render.
  int tapTop = 0;
  int tapBottom = 0;
  // Cursor in the bottom tab band, or -1 while it is on the page. Left/Right step the month on
  // this screen, so the band cannot own them all the time: Down past the end of the scroll moves
  // the cursor into it, Up takes it back out.
  int tabFocus = -1;
  // The Refresh Stats row under the calendar: focused by Down at the end of the page, and its
  // on-screen rect for taps (empty while scrolled out of view). Recomputed every render.
  bool refreshFocused = false;
  Rect refreshRow{};

  // Choice 0 is every language together; 1..N are the languages the store has records for, most
  // read first, with books of no language last.
  std::vector<ReadingStatsStore::LanguageSummary> languages;
  bool readsOnlyCharLanguages = false;  // no time in another language; books of unknown language do not matter
  // The stats tables, held while this screen is open.
  std::optional<ReadingStatsStore::Loaded> stats_;
  std::vector<std::string> languageLabels;
  int selectedLanguage = 0;
  // The header title's tap target. Empty without a menu or before the first render.
  Rect titleHit{};

  // nullptr for All languages, which reads the store's unfiltered totals.
  const char* selectedCode() const;
  bool hasLanguageMenu() const { return languageLabels.size() > 1; }
  void openLanguageMenu();
  static std::string makeLanguageLabel(const char* code);
  // Month chevrons and days. True when the tap was used.
  bool handleCalendarTap();
  void stepMonth(int delta);
  void startRefresh();

  // TabRing::Host. The page is one scrolling view, so the cursor is either on the page (Confirm
  // opens the language menu from anywhere on it) or in the bottom bar.
  int ringTopTabCount() const override { return 0; }
  int ringActiveTopTab() const override { return 0; }
  void ringSelectTopTab(int) override {}
  HomeTab ringBottomTab() const override { return HomeTab::Stats; }
  // Left/Right step the month on the page.
  bool ringContentLeftRightToBar() const override { return false; }
  TabRing::Focus ringFocus() const override {
    return tabFocus >= 0 ? TabRing::Focus::BottomBar : TabRing::Focus::Content;
  }
  void ringSetFocus(TabRing::Focus focus, bool atEnd) override;
  int& ringBarSlot() override { return tabFocus; }
  void ringChanged() override { requestUpdate(); }

 public:
  explicit ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReadingStats", renderer, mappedInput) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
};
