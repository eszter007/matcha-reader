#include "HomeTabBar.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "UITheme.h"
#include "activities/Activity.h"
#include "icons/tabBarIcons.h"
#include "util/PluginTabs.h"

namespace {
constexpr int ICON_SIZE = 32;

struct TabIcons {
  const uint8_t* outline;
  const uint8_t* filled;
};

// Index order must match HomeTab.
constexpr TabIcons ICONS[HomeTabBar::COUNT] = {
    {HomeIcon, HomeFilledIcon},
    {LibraryTabIcon, LibraryTabFilledIcon},
    {TransferTabIcon, TransferTabFilledIcon},
    {StatsIcon, StatsFilledIcon},
    {SettingsTabIcon, SettingsTabFilledIcon},
    {PluginsTabIcon, PluginsTabFilledIcon},
    {FlashcardsTabIcon, FlashcardsTabFilledIcon},
};

// Left to right on screen. Settings stays at the end.
constexpr HomeTab SLOTS[HomeTabBar::COUNT] = {HomeTab::Home,       HomeTab::Library, HomeTab::Transfer, HomeTab::Stats,
                                              HomeTab::Flashcards, HomeTab::Plugins, HomeTab::Settings};

bool shows(const HomeTab tab) {
  switch (tab) {
    case HomeTab::Plugins:
      // Opt-in: Settings -> Plugins -> Show in Tab Bar, while plugins are on.
      return SETTINGS.pluginsEnabled && SETTINGS.pluginsInTabBar;
    case HomeTab::Flashcards:
#if CROSSPOINT_DESSEN_APPS
      return plugintabs::installed(plugintabs::Tab::Flashcards);
#else
      return false;
#endif
    default:
      return true;
  }
}

// Horizontal band the slots divide up: the theme's side padding, so the outer icons line up with
// the header's clock and battery.
int barLeft() { return UITheme::getInstance().getMetrics().headerSidePadding; }

int barWidth(const GfxRenderer& renderer) { return renderer.getScreenWidth() - 2 * barLeft(); }

int slotStep(const GfxRenderer& renderer) { return barWidth(renderer) / HomeTabBar::count(); }
}  // namespace

bool HomeTabBar::enabled() { return UITheme::hasCoverGridHome(); }

int HomeTabBar::count() {
  int visible = 0;
  for (const HomeTab tab : SLOTS) visible += shows(tab);
  return visible;
}

HomeTab HomeTabBar::tabAt(const int slot) {
  int visible = 0;
  for (const HomeTab tab : SLOTS) {
    if (!shows(tab)) continue;
    if (visible++ == slot) return tab;
  }
  return HomeTab::Count;
}

int HomeTabBar::slotOf(const HomeTab tab) {
  int visible = 0;
  for (const HomeTab slotTab : SLOTS) {
    if (!shows(slotTab)) continue;
    if (slotTab == tab) return visible;
    ++visible;
  }
  return -1;
}

int HomeTabBar::height() { return UITheme::getInstance().getMetrics().coverGridTabBarHeight; }

int HomeTabBar::top(const GfxRenderer& renderer) { return renderer.getScreenHeight() - height(); }

bool HomeTabBar::showsBackButton(const bool atTabRoot) { return !(enabled() && atTabRoot); }

int HomeTabBar::bottomInset() { return enabled() ? height() : UITheme::getInstance().getMetrics().buttonHintsHeight; }

void HomeTabBar::draw(const GfxRenderer& renderer, const HomeTab active, const int focused) {
  const int bandTop = top(renderer);
  const int slots = count();
  const int step = barWidth(renderer) / slots;
  if (step <= 0) return;
  const int iconY = bandTop + (height() - ICON_SIZE) / 2;

  renderer.fillRect(0, bandTop, renderer.getScreenWidth(), height(), false);

  // The ring marks where the cursor sits, including on the tab you are already in: a button
  // board's cursor enters the band on the active slot, and with nothing drawn there the first
  // Left/Right press looked like a dead key. Nothing moves a cursor into the band on a board
  // without those keys, so `focused` is simply -1 there. On a touch board it shows only while
  // buttons are in use; the filled icon marks the tab you are in.
  const int cursor = MappedInputManager::buttonCursorShown() ? focused : -1;
  for (int i = 0; i < slots; ++i) {
    const int slotX = barLeft() + i * step;
    const HomeTab tab = tabAt(i);
    // The tabs can change mid-draw, from the loop task.
    if (tab == HomeTab::Count) break;
    const auto& icons = ICONS[static_cast<int>(tab)];
    if (i == cursor) {
      UITheme::drawFocusRing(renderer, Rect{slotX, bandTop, step, height()});
    }
    renderer.drawIcon(tab == active ? icons.filled : icons.outline, slotX + (step - ICON_SIZE) / 2, iconY, ICON_SIZE);
  }
}

int HomeTabBar::hitTest(const MappedInputManager& input, const GfxRenderer& renderer, bool& tapped) {
  tapped = false;
  const int step = slotStep(renderer);
  if (step <= 0) return -1;
  int col = 0;
  const auto hit = input.colTouch(col, barLeft(), step, count(), top(renderer), renderer.getScreenHeight());
  if (hit == MappedInputManager::RowTouch::None) return -1;
  tapped = hit == MappedInputManager::RowTouch::Tap;
  return col;
}

HomeTabBar::Input HomeTabBar::route(const MappedInputManager& input, const GfxRenderer& renderer, const HomeTab current,
                                    int& focus, const bool allowButtons) {
  return routeAs(input, renderer, current, current, focus, allowButtons, nullptr);
}

HomeTabBar::Input HomeTabBar::routeBelowRoot(const MappedInputManager& input, const GfxRenderer& renderer,
                                             const HomeTab own, int& focus, HomeTab& opened) {
  return routeAs(input, renderer, own, HomeTab::Count, focus, true, &opened);
}

HomeTabBar::Input HomeTabBar::routeAs(const MappedInputManager& input, const GfxRenderer& renderer,
                                      const HomeTab current, const HomeTab activeAs, int& focus,
                                      const bool allowButtons, HomeTab* opened) {
  if (!enabled()) return Input::None;

  const auto open = [&](const HomeTab tab) {
    if (tab == activeAs) return;
    if (opened) *opened = tab;
    activate(tab, activeAs);
  };

  bool tapped = false;
  const int hit = hitTest(input, renderer, tapped);
  if (hit >= 0) {
    if (tapped) open(tabAt(hit));
    return Input::Consumed;
  }

  if (!allowButtons) return Input::None;

  // The first Left/Right parks the cursor on the tab you are in, so the band lights up where the
  // user already is rather than jumping to an end. Taken on the press: Left/Right are also
  // NavPrevious/NavNext, which the lists act on at the press, so a release here would come after
  // the list had already moved the cursor out of the band.
  const int n = count();
  const int from = focus >= 0 ? focus : std::max(slotOf(current), 0);
  if (input.wasPressed(MappedInputManager::Button::Left)) {
    focus = (from + n - 1) % n;
    return Input::FocusMoved;
  }
  if (input.wasPressed(MappedInputManager::Button::Right)) {
    focus = (from + 1) % n;
    return Input::FocusMoved;
  }
  if (focus >= 0 && input.wasReleased(MappedInputManager::Button::Confirm)) {
    if (focus == slotOf(activeAs)) return Input::Exited;
    open(tabAt(focus));
    return Input::Consumed;
  }
  return Input::None;
}

void HomeTabBar::activate(const HomeTab tab, const HomeTab current) {
  if (tab == current) return;
  switch (tab) {
    case HomeTab::Home:
      activityManager.goHome();
      break;
    case HomeTab::Library:
      activityManager.goToLibrary();
      break;
    case HomeTab::Transfer:
      activityManager.goToFileTransfer();
      break;
    case HomeTab::Stats:
      activityManager.goToReadingStats();
      break;
    case HomeTab::Flashcards:
      activityManager.goToFlashcards();
      break;
    case HomeTab::Settings:
      activityManager.goToSettings();
      break;
    case HomeTab::Plugins:
      activityManager.goToPlugins();
      break;
    default:
      break;
  }
}
