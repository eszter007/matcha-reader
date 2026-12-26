#include "SettingsActivity.h"

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "AboutActivity.h"
#include "BleSettingsActivity.h"
#include "ButtonRemapActivity.h"
#include "ClearCacheActivity.h"
#if CROSSPOINT_CELLULAR
#include "CellularActivity.h"
#endif
#include "ClockSettingsActivity.h"
#include "CrossPointSettings.h"
#include "DictionaryDownloadActivity.h"
#include "EnumSettingPopup.h"
#include "FontDownloadActivity.h"
#include "HomeButtonSettingsActivity.h"
#include "HyphenationLanguagesActivity.h"
#include "KOReaderSettingsActivity.h"
#include "KeyboardLayoutsActivity.h"
#include "LanguageSelectActivity.h"
#include "MappedInputManager.h"
#include "OpdsServerListActivity.h"
#include "OtaUpdateActivity.h"
#include "SdCardFontSystem.h"
#include "SdFirmwareUpdateActivity.h"
#include "SettingsList.h"
#if CROSSPOINT_DESSEN_APPS
#include "util/HomeApps.h"
#endif
#include "SilentRestart.h"
#include "StatusBarSettingsActivity.h"
#include "TextProfileMenuActivity.h"
#include "TranslationSettingsActivity.h"
#include "activities/home/StatsSyncActivity.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/IntervalSelectionActivity.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"
#include "util/NightLight.h"
#include "util/PluginEvents.h"
#include "util/TaskWatchdog.h"

namespace fui = freeink::ui;

namespace {
// Shared-list filtering for this board; false drops the row from the device UI
// (it stays in the shared list for the web settings API).
SettingsSection sectionFor(const SettingInfo& setting);

// A value wider than this share of the screen is cut with an ellipsis, so the row's label stays
// readable (a long server address otherwise covers it).
constexpr int MAX_VALUE_WIDTH_PERCENT = 55;

void fitValueWidth(const fui::DrawTarget& target, const fui::TextStyle& style, const int16_t maxWidth,
                   std::string& value) {
  if (target.measureText(style.font, value.c_str(), style).width <= maxWidth) return;
  static constexpr char ELLIPSIS[] = "\xE2\x80\xA6";
  // The longest prefix ending at a UTF-8 character start that fits with the ellipsis. Every
  // length tried is a character start; lo always fits (0 does), hi is an upper bound.
  const auto isStart = [&value](const size_t at) {
    return at >= value.size() || (static_cast<uint8_t>(value[at]) & 0xC0) != 0x80;
  };
  size_t lo = 0;
  size_t hi = value.size();
  std::string candidate;
  while (lo < hi) {
    size_t mid = lo + (hi - lo + 1) / 2;
    while (mid > lo && !isStart(mid)) mid--;
    if (mid == lo) {
      mid = lo + 1;
      while (mid <= hi && !isStart(mid)) mid++;
      if (mid > hi) break;
    }
    candidate.assign(value, 0, mid);
    candidate += ELLIPSIS;
    if (target.measureText(style.font, candidate.c_str(), style).width <= maxWidth) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  while (lo > 0 && value[lo - 1] == ' ') lo--;
  value.resize(lo);
  value += ELLIPSIS;
}

bool showOnDevice(const SettingInfo& setting) {
  if (sectionFor(setting) == SettingsSection::End || home_button::isSetting(setting.valuePtr)) return false;
  if (setting.valuePtr == &CrossPointSettings::fadingFix && !CrossPointSettings::fadingFixSupported()) return false;
  // Merged into the Text Settings screen.
  if (setting.category == StrId::STR_CAT_READER && setting.inTextSettings) return false;
  // The page swipes only apply while Touch Reader Controls is on.
  if ((setting.valuePtr == &CrossPointSettings::nextPageSwipe ||
       setting.valuePtr == &CrossPointSettings::prevPageSwipe) &&
      SETTINGS.touchReaderControls == CrossPointSettings::TOUCH_READER_OFF) {
    return false;
  }
#if FREEINK_CAP_FRONTLIGHT
  // Light Schedule: each row only for the mode that uses it.
  const uint8_t lightMode = SETTINGS.nightLightMode;
  if (setting.valuePtr == &CrossPointSettings::nightLightStart ||
      setting.valuePtr == &CrossPointSettings::nightLightEnd) {
    return lightMode == CrossPointSettings::NIGHT_LIGHT_CUSTOM;
  }
  if (setting.valuePtr == &CrossPointSettings::nightLightBrightness ||
      setting.valuePtr == &CrossPointSettings::nightLightSwitch) {
    return lightMode != CrossPointSettings::NIGHT_LIGHT_OFF;
  }
  if (setting.valuePtr == &CrossPointSettings::nightLightWarmth) {
    return lightMode != CrossPointSettings::NIGHT_LIGHT_OFF && Frontlight.hasColorTemperature();
  }
#endif
  // Only the language tabs have an Unknown one to hide.
  if (setting.valuePtr == &CrossPointSettings::hideUnknownLanguages && !SETTINGS.showLanguageStats) return false;
  // These only feed the CrossPoint list view: the cover grid keeps its own index and lists every
  // book the card scan finds, so a book dropped from recents is simply found again.
  if ((setting.valuePtr == &CrossPointSettings::libraryUseMetadata ||
       setting.valuePtr == &CrossPointSettings::removeReadBooksFromRecents ||
       setting.valuePtr == &CrossPointSettings::libraryRecentOpenedOnly) &&
      SETTINGS.libraryView != CrossPointSettings::LIBRARY_VIEW_LIST) {
    return false;
  }
  return true;
}

// End = not a row here: other categories (KOReader Sync, Status Bar, ...)
// only group the web UI; their rows live on their own sub-screens.
// Shortcuts rows sit in the Controls groups; in a book, Reader Settings lists them alone.
SettingsSection sectionFor(const SettingInfo& setting) {
  if (setting.category == StrId::STR_CAT_DISPLAY) return SettingsSection::Display;
  if (setting.category == StrId::STR_CAT_READER) return SettingsSection::Reader;
  if (setting.category == StrId::STR_CAT_CONTROLS) return SettingsSection::Controls;
  if (setting.category == StrId::STR_CAT_SYSTEM) return SettingsSection::System;
  if (setting.category == StrId::STR_CAT_LIBRARY) return SettingsSection::Library;
  if (setting.category == StrId::STR_CAT_SLEEP) return SettingsSection::Sleep;
  if (setting.category == StrId::STR_STATS) return SettingsSection::Insights;
  if (setting.category == StrId::STR_CAT_SHORTCUTS) return SettingsSection::Controls;
  // Listed on its own page, opened from the Light Schedule row in Display.
  if (setting.category == StrId::STR_CAT_LIGHT_SCHEDULE) return SettingsSection::Display;
  return SettingsSection::End;
}

// The shared long-press setting deliberately appears in both button groups.
bool belongsToControlsGroup(const SettingInfo& setting, ControlsGroup group) {
  const auto field = setting.valuePtr;
  const bool power = field == &CrossPointSettings::shortPwrBtn || field == &CrossPointSettings::powerUpAction ||
                     field == &CrossPointSettings::powerDownAction ||
                     (setting.key && std::strcmp(setting.key, "doublePwrBtn") == 0);
  const bool menu = setting.key && std::strcmp(setting.key, "longPressMenuFunction") == 0;
  const bool shared = field == &CrossPointSettings::longPressButtonBehavior;
  switch (group) {
    case ControlsGroup::Power:
      return power;
    case ControlsGroup::Front:
      return shared || menu || field == &CrossPointSettings::frontButtonFollowOrientation ||
             field == &CrossPointSettings::backShortToFileBrowser;
    case ControlsGroup::Side:
      return shared || field == &CrossPointSettings::upperSideButtonAction ||
             field == &CrossPointSettings::lowerSideButtonAction;
    case ControlsGroup::Touch:
      return field == &CrossPointSettings::touchReaderControls || field == &CrossPointSettings::nextPageSwipe ||
             field == &CrossPointSettings::tiltPageTurn || field == &CrossPointSettings::prevPageSwipe ||
             field == &CrossPointSettings::menuSwipeUp || field == &CrossPointSettings::edgeLightSwipes;
    case ControlsGroup::Root:
      return !belongsToControlsGroup(setting, ControlsGroup::Power) &&
             !belongsToControlsGroup(setting, ControlsGroup::Front) &&
             !belongsToControlsGroup(setting, ControlsGroup::Side) &&
             !belongsToControlsGroup(setting, ControlsGroup::Touch);
  }
  return false;
}

// Device-only action rows added per section, beyond the shared list (System has the most).
constexpr size_t EXTRA_ROWS_PER_SECTION = 8;
}  // namespace

void SettingsActivity::rebuildSettings() {
  // Pick up any fonts uploaded/deleted over the web server since the last
  // reader activity ran — otherwise the font-family picker shows stale list.
  sdFontSystem.refreshIfDirty();

  // Rescan /dictionaries on every rebuild of Reader: cheap (one directory listing) and
  // picks up dictionaries copied to the SD card since the last visit.
  std::vector<DictionaryEntry> dictionaries;
  if (section == SettingsSection::Reader) DictionaryRegistry::discover(dictionaries);

  // Copy only the rows of the one category shown here; each section's title is its category
  // (Connectivity's matches none: it has only action rows).
  const bool dictionaryPage = subCategory == StrId::STR_DICTIONARY_SETTINGS;
  // Controls takes the Shortcuts rows too: its groups sort both categories.
  const bool controlsPage = section == SettingsSection::Controls && subCategory == StrId::STR_NONE_OPT;
  const StrId category = subCategory != StrId::STR_NONE_OPT && !dictionaryPage ? subCategory
                         : controlsPage                                        ? StrId::STR_NONE_OPT
                                        : SETTINGS_SECTION_TITLES[static_cast<size_t>(section)];
  auto all = getSettingsList(&sdFontSystem.registry(), &dictionaries, category);

  const auto belongsHere = [this, dictionaryPage](const SettingInfo& setting) {
    if (!showOnDevice(setting)) return false;
    if (dictionaryPage) return dictionaryRowOrder(setting) >= 0;
    if (subCategory != StrId::STR_NONE_OPT) return setting.category == subCategory;
    if (sectionFor(setting) != section || dictionaryRowOrder(setting) >= 0) return false;
    // Controls shows its rows by group; in a book, Reader Settings opens the Shortcuts rows alone.
    if (section == SettingsSection::Controls) return belongsToControlsGroup(setting, controlsGroup);
    return setting.category != StrId::STR_CAT_LIGHT_SCHEDULE;
  };
  const size_t count = std::count_if(all.begin(), all.end(), belongsHere);
  settings.clear();
  settings.reserve(count + EXTRA_ROWS_PER_SECTION);

  const auto addAction = [this](SettingsSection target, StrId name, SettingAction action) {
    if (target == section && subCategory == StrId::STR_NONE_OPT) {
      settings.push_back(SettingInfo::Action(name, action));
    }
  };

  // Sub-screens and per-board configurators lead their section, above its own rows.
  addAction(SettingsSection::Reader, StrId::STR_TEXT_SETTINGS, SettingAction::TextSettings);
  addAction(SettingsSection::Reader, StrId::STR_DICTIONARY_SETTINGS, SettingAction::DictionarySettings);
  addAction(SettingsSection::Reader, StrId::STR_TRANSLATION_SETTINGS, SettingAction::TranslationSettings);
  addAction(SettingsSection::Reader, StrId::STR_HYPHENATION_LANGUAGES, SettingAction::HyphenationLanguages);
  if (section == SettingsSection::Controls && subCategory == StrId::STR_NONE_OPT) {
    // Remapping assigns four roles to four distinct physical front keys.
    const bool canRemapFront = !BoardConfig::hasTouch() && BoardConfig::hasHorizontalKeys();
    if (controlsGroup == ControlsGroup::Root) {
      if (BoardConfig::hasHomeKey()) {
        addAction(section, StrId::STR_HOME_BUTTON, SettingAction::HomeButton);
      }
      const auto addGroup = [&](ControlsGroup group, StrId title, SettingAction action) {
        if (std::any_of(all.begin(), all.end(),
                        [&](const SettingInfo& setting) {
                          return sectionFor(setting) == section && showOnDevice(setting) &&
                                 belongsToControlsGroup(setting, group);
                        }) ||
            (group == ControlsGroup::Front && canRemapFront)) {
          addAction(section, title, action);
        }
      };
      addGroup(ControlsGroup::Power, StrId::STR_POWER_BUTTON, SettingAction::ControlsPower);
      if (!BoardConfig::hasTouch()) {
        addGroup(ControlsGroup::Front, StrId::STR_FRONT_BUTTONS, SettingAction::ControlsFront);
      }
      addGroup(ControlsGroup::Side, StrId::STR_SIDE_BUTTONS, SettingAction::ControlsSide);
      addGroup(ControlsGroup::Touch, StrId::STR_TAPS_AND_GESTURES, SettingAction::ControlsTouch);
    } else if (controlsGroup == ControlsGroup::Front && canRemapFront) {
      addAction(section, StrId::STR_REMAP_FRONT_BUTTONS, SettingAction::RemapFrontButtons);
    }
#if FREEINK_CAP_TOUCH
    if (controlsGroup == ControlsGroup::Touch && BoardConfig::hasTouch()) {
      addAction(section, StrId::STR_TAP_ZONES, SettingAction::TapZones);
    }
#endif
  }
  // The Home key's gestures lead the Shortcuts sub-screen.
  if (subCategory == StrId::STR_CAT_SHORTCUTS && BoardConfig::hasHomeKey()) {
    settings.push_back(SettingInfo::Action(StrId::STR_HOME_BUTTON, SettingAction::HomeButton));
  }

  for (auto& setting : all) {
    if (!belongsHere(setting)) continue;
    if (section == SettingsSection::Controls && subCategory == StrId::STR_NONE_OPT &&
        setting.valuePtr == &CrossPointSettings::longPressButtonBehavior) {
      setting.nameId = StrId::STR_PAGE_TURN_LONG_PRESS;
    }
    const bool isUiTheme = setting.nameId == StrId::STR_UI_THEME;
    settings.push_back(std::move(setting));
    if (isUiTheme) {
      addAction(SettingsSection::Display, StrId::STR_UI_FONT, SettingAction::UiFont);
#if CROSSPOINT_DESSEN_APPS
      addAction(SettingsSection::Display, StrId::STR_HOME_LAUNCHER, SettingAction::HomeApp);
#endif
    }
  }
  if (section == SettingsSection::Controls && controlsGroup == ControlsGroup::Front) {
    for (const char* key : {"longPressButtonBehavior", "longPressMenuFunction"}) {
      const auto row = std::find_if(settings.begin(), settings.end(), [key](const SettingInfo& setting) {
        return setting.key && std::strcmp(setting.key, key) == 0;
      });
      if (row != settings.end()) std::rotate(row, row + 1, settings.end());
    }
  }
#if FREEINK_DEVICE_EEGO_A4
  if (BoardConfig::isEegoA4()) {
    addAction(SettingsSection::Display, StrId::STR_EEGO_A4_CALIBRATE_DISPLAY, SettingAction::CalibrateDisplay);
  }
#endif

  if (dictionaryPage) {
    std::sort(settings.begin(), settings.end(),
              [](const SettingInfo& a, const SettingInfo& b) { return dictionaryRowOrder(a) < dictionaryRowOrder(b); });
  }

  // Rebuild sits directly under the view picker. It rebuilds the CLX1 index, so it is offered
  // only when that index is what the Library entry opens.
  if (section == SettingsSection::Library && !settings.empty() &&
      SETTINGS.libraryView == CrossPointSettings::LIBRARY_VIEW_LIST) {
    settings.insert(settings.begin() + 1,
                    SettingInfo::Action(StrId::STR_LIBRARY_REBUILD, SettingAction::RebuildLibraryIndex));
  }

#if FREEINK_CAP_FRONTLIGHT
  // Light Schedule sits just above Night Mode, the other light-and-dark row.
  if (section == SettingsSection::Display && subCategory == StrId::STR_NONE_OPT && Frontlight.present()) {
    const auto nightMode = std::find_if(settings.begin(), settings.end(), [](const SettingInfo& setting) {
      return setting.valuePtr == &CrossPointSettings::screenInverted;
    });
    settings.insert(nightMode, SettingInfo::Action(StrId::STR_CAT_LIGHT_SCHEDULE, SettingAction::LightSchedule));
  }
#endif

  // No Manage Fonts row: it sits at the bottom of the font list inside Text Settings.
  addAction(SettingsSection::Reader, StrId::STR_CUSTOMISE_STATUS_BAR, SettingAction::CustomiseStatusBar);

  addAction(SettingsSection::System, StrId::STR_ABOUT, SettingAction::About);
  // On every board: Matcha keeps a system clock without an RTC, and the zone picked here decides
  // reading-stats day boundaries.
  addAction(SettingsSection::System, StrId::STR_CLOCK, SettingAction::ClockSettings);
  addAction(SettingsSection::System, StrId::STR_CLEAR_READING_CACHE, SettingAction::ClearCache);
  addAction(SettingsSection::System, StrId::STR_LANGUAGE, SettingAction::Language);
  addAction(SettingsSection::System, StrId::STR_KEYBOARD_LAYOUTS, SettingAction::KeyboardLayouts);
  addAction(SettingsSection::System, StrId::STR_PLUGINS, SettingAction::Plugins);
  // Firmware updates last: they replace the running image. OTA fetches this board's own release
  // asset (see OtaUpdater). The Picco's stock layout has one app slot (partitions_picco.csv), so
  // it cannot update itself either way.
  if (!BoardConfig::isPicco()) {
    addAction(SettingsSection::System, StrId::STR_CHECK_UPDATES, SettingAction::CheckForUpdates);
    addAction(SettingsSection::System, StrId::STR_SD_FIRMWARE_UPDATE, SettingAction::SdFirmwareUpdate);
  }

  // The custom day start sits under its dropdown and shows the time.
  if (SETTINGS.statsDayStartMode == CrossPointSettings::DAY_START_CUSTOM) {
    addAction(SettingsSection::Insights, StrId::STR_CUSTOM_TIME, SettingAction::StatsDayStart);
  }
  addAction(SettingsSection::Insights, StrId::STR_SYNC_STATS, SettingAction::SyncStats);
  addAction(SettingsSection::Connectivity, StrId::STR_WIFI_NETWORKS, SettingAction::Network);
#if CROSSPOINT_CELLULAR
  addAction(SettingsSection::Connectivity, StrId::STR_4G, SettingAction::Cellular);
#endif
  if (bleturner::status().compiledIn) {
    addAction(SettingsSection::Connectivity, StrId::STR_BT_PAGE_TURNER, SettingAction::Bluetooth);
  }
  addAction(SettingsSection::Connectivity, StrId::STR_KOREADER_SYNC, SettingAction::KOReaderSync);
  addAction(SettingsSection::Connectivity, StrId::STR_OPDS_SERVERS, SettingAction::OPDSBrowser);
  rebuildRowItems();
}

SettingsActivity::SettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                   const SettingsSection section, const StrId subCategory,
                                   const ControlsGroup controlsGroup)
    : UiListActivity("Settings", renderer, mappedInput),
      section(section),
      subCategory(subCategory),
      controlsGroup(controlsGroup) {}

void SettingsActivity::onEnter() {
  UiListActivity::onEnter();

  editor.beginQuickResumeSync();

  rebuildSettings();
}

// Rebuilds rowValues_/rowItems_ (label + actionValue) for settings.
// Structural — call only when the setting list changes, never from
// buildScreen(), which only refreshes rowValues_ content and rowItems_[].value
// pointers in place.
void SettingsActivity::rebuildRowItems() {
  rowValues_.assign(settings.size(), std::string());
  rowItems_.clear();
  rowItems_.reserve(settings.size());
  for (size_t i = 0; i < settings.size(); i++) {
    fui::ListItem item;
    item.label = I18N.get(settings[i].nameId);
    item.actionValue = static_cast<int16_t>(i);
    rowItems_.push_back(item);
  }
}

const char* SettingsActivity::headerTitle() const {
  if (subCategory != StrId::STR_NONE_OPT) return I18N.get(subCategory);
  switch (controlsGroup) {
    case ControlsGroup::Power:
      return tr(STR_POWER_BUTTON);
    case ControlsGroup::Front:
      return tr(STR_FRONT_BUTTONS);
    case ControlsGroup::Side:
      return tr(STR_SIDE_BUTTONS);
    case ControlsGroup::Touch:
      return tr(STR_TAPS_AND_GESTURES);
    case ControlsGroup::Root:
      break;
  }
  return I18N.get(SETTINGS_SECTION_TITLES[static_cast<size_t>(section)]);
}

void SettingsActivity::activateIndex(const int index) {
  if (optionPopup.isActive()) return;
  // Most rows repaint a different surface (popup, sub-activity, new value);
  // a lingering tap flash would gray an unrelated element.
  app.clearTapFlash();
  nav.selected = index;
  toggleSelectedSetting();
  requestUpdate();
}

void SettingsActivity::applyUiSettingChange(uint8_t CrossPointSettings::* valuePtr) {
  // Theme changes take effect immediately, on this screen — reload the theme
  // and re-derive the app's tokens so the very next repaint is in the new look.
  if (valuePtr != &CrossPointSettings::uiTheme) {
    return;
  }
  UITheme::getInstance().reload();
  // Re-derive the shared tokens for the new look; the gate stays closed until
  // the repaint that rebuilds the interaction table in the new layout.
  resetUi();
}

bool SettingsActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void SettingsActivity::saveSettings() { SETTINGS.saveToFile(); }

void SettingsActivity::commitSettingChange(uint8_t CrossPointSettings::* valuePtr) {
  // A schedule edit takes effect now: the light may switch, and its saved on/off state with it.
  if (subCategory == StrId::STR_CAT_LIGHT_SCHEDULE) nightlight::refresh();
  SETTINGS.saveToFile();
  rebuildSettings();
  applyUiSettingChange(valuePtr);
}

void SettingsActivity::toggleSelectedSetting() {
  mappedInput.resetHomeButtonInput();
  const int selectedSetting = nav.selected;
  if (selectedSetting < 0 || selectedSetting >= static_cast<int>(settings.size())) {
    return;
  }

  const auto& setting = settings[selectedSetting];
  if (setting.type != SettingType::ACTION) {
    if (editor.editValue(setting) == SettingRowEditor::EditResult::Changed) {
      // Rows can appear/disappear with a change (e.g. the footnote-back toggle).
      nav.selected = std::min(selectedSetting, static_cast<int>(settings.size()) - 1);
    }
    return;
  }

  switch (setting.action) {
    case SettingAction::ControlsPower:
    case SettingAction::ControlsFront:
    case SettingAction::ControlsSide:
    case SettingAction::ControlsTouch: {
      ControlsGroup group = ControlsGroup::Root;
      switch (setting.action) {
        case SettingAction::ControlsPower:
          group = ControlsGroup::Power;
          break;
        case SettingAction::ControlsFront:
          group = ControlsGroup::Front;
          break;
        case SettingAction::ControlsSide:
          group = ControlsGroup::Side;
          break;
        case SettingAction::ControlsTouch:
          group = ControlsGroup::Touch;
          break;
        default:
          break;  // Only the four group actions reach this branch.
      }
      // The activity stack owns the child until Back returns to this menu.
      auto activity = makeUniqueNoThrow<SettingsActivity>(renderer, mappedInput, SettingsSection::Controls,
                                                          StrId::STR_NONE_OPT, group);
      if (!activity) {
        LOG_ERR("SET", "OOM: Controls settings (%u bytes)", static_cast<unsigned>(sizeof(SettingsActivity)));
        return;
      }
      startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
      return;
    }
    case SettingAction::ShortcutsSettings:
    case SettingAction::DictionarySettings:
    case SettingAction::LightSchedule: {
      const StrId page = setting.action == SettingAction::ShortcutsSettings ? StrId::STR_CAT_SHORTCUTS
                         : setting.action == SettingAction::LightSchedule   ? StrId::STR_CAT_LIGHT_SCHEDULE
                                                                            : StrId::STR_DICTIONARY_SETTINGS;
      auto activity = makeUniqueNoThrow<SettingsActivity>(renderer, mappedInput, section, page);
      if (!activity) {
        LOG_ERR("SET", "OOM: settings sub-screen");
        return;
      }
      startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
      return;
    }
    case SettingAction::InstallDictionary: {
      const char* folder = dictionaryRowFolder(setting.nameId);
      if (!folder) return;
      auto activity = makeUniqueNoThrow<DictionaryDownloadActivity>(renderer, mappedInput, folder, setting.nameId);
      if (!activity) {
        LOG_ERR("SET", "OOM: DictionaryDownloadActivity");
        return;
      }
      startActivityForResult(std::move(activity), [this](const ActivityResult&) { rebuildSettings(); });
      return;
    }
    case SettingAction::TranslationSettings: {
      auto activity = makeUniqueNoThrow<TranslationSettingsActivity>(renderer, mappedInput);
      if (!activity) {
        LOG_ERR("SET", "OOM: translation settings");
        return;
      }
      startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
      return;
    }
    case SettingAction::StatsDayStart:
      editor.openDayStartPicker();
      break;
    case SettingAction::SyncStats: {
      auto activity = makeUniqueNoThrow<StatsSyncActivity>(renderer, mappedInput, StatsSyncActivity::Origin::Settings);
      if (!activity) {
        LOG_ERR("SETTINGS", "OOM: StatsSyncActivity");
        return;
      }
      startActivityForResult(std::move(activity), [](const ActivityResult&) { SETTINGS.saveToFile(); });
      return;
    }
#if CROSSPOINT_CELLULAR
    case SettingAction::Cellular: {
      auto activity = makeUniqueNoThrow<CellularActivity>(renderer, mappedInput);
      if (!activity) {
        LOG_ERR("SETTINGS", "OOM: CellularActivity");
        return;
      }
      startActivityForResult(std::move(activity), nullptr);
      return;
    }
#endif
    case SettingAction::Bluetooth: {
      auto activity = makeUniqueNoThrow<BleSettingsActivity>(renderer, mappedInput);
      if (!activity) {
        LOG_ERR("SETTINGS", "OOM: BleSettingsActivity");
        return;
      }
      startActivityForResult(std::move(activity), [](const ActivityResult&) { SETTINGS.saveToFile(); });
      return;
    }
    case SettingAction::TextSettings: {
      auto activity = makeUniqueNoThrow<TextProfileMenuActivity>(renderer, mappedInput);
      if (!activity) {
        LOG_ERR("SETTINGS", "OOM: TextProfileMenuActivity");
        return;
      }
      startActivityForResult(std::move(activity), [this](const ActivityResult&) { rebuildSettings(); });
      return;
    }
    case SettingAction::HyphenationLanguages:
      if (auto activity = makeUniqueNoThrow<HyphenationLanguagesActivity>(renderer, mappedInput)) {
        startActivityForResult(std::move(activity), [](const ActivityResult&) {});
      } else {
        LOG_ERR("SETTINGS", "OOM: HyphenationLanguagesActivity");
      }
      return;
    case SettingAction::Plugins:
      // A switch row: flips in place.
      SETTINGS.pluginsEnabled = SETTINGS.pluginsEnabled ? 0 : 1;
      // Turning plugins on brings back a dismissed Plugin Hub install row.
      if (SETTINGS.pluginsEnabled) SETTINGS.pluginHubPromptHidden = 0;
      SETTINGS.saveToFile();
      // Applies to event delivery now, not after a reboot.
      pluginevents::refreshSubscriptions();
      return;
    case SettingAction::UiFont: {
      const auto& families = sdFontSystem.registry().getFamilies();
      std::vector<std::string> options;
      options.reserve(families.size() + 1);
      options.emplace_back(tr(STR_DEFAULT_VALUE));
      int current = 0;
      for (const auto& fam : families) {
        if (!SdCardFontSystem::supportsUiFont(fam)) continue;
        if (fam.name == sdFontSystem.activeUiFontName()) current = static_cast<int>(options.size());
        options.push_back(fam.name);
      }
      optionPopup.show(StrId::STR_UI_FONT, std::move(options), current, [this](const int idx) {
        const char* name = idx == 0 ? "" : optionPopup.optionLabel(idx);
        bool applied;
        {
          RenderLock lock;
          if (strcmp(name, sdFontSystem.activeUiFontName()) == 0 && strcmp(name, SETTINGS.uiFontFamilyName) == 0)
            return;
          char previous[sizeof(SETTINGS.uiFontFamilyName)];
          snprintf(previous, sizeof(previous), "%s", sdFontSystem.activeUiFontName());
          applied = sdFontSystem.applyUiFont(renderer, name);
          if (!applied && previous[0] != '\0') sdFontSystem.applyUiFont(renderer, previous);
          resetUi();
          if (!applied) {
            const char* const errorOptions[] = {tr(STR_OK_BUTTON)};
            optionPopup.showMessage("", tr(STR_UI_FONT_LOAD_FAILED), errorOptions, 1, 0, nullptr);
            redrawPopupBackground = true;
          }
        }
        if (!applied) return;
        if (strcmp(name, SETTINGS.uiFontFamilyName) != 0) {
          snprintf(SETTINGS.uiFontFamilyName, sizeof(SETTINGS.uiFontFamilyName), "%s", name);
          SETTINGS.saveToFile();
        }
        rebuildSettings();
      });
      requestUpdate();
      return;
    }
#if CROSSPOINT_DESSEN_APPS
    case SettingAction::HomeApp: {
      const std::vector<HomeApp> apps = scanHomeApps();
      std::vector<std::string> options;
      options.reserve(apps.size() + 1);
      options.emplace_back(tr(STR_DEFAULT_VALUE));
      int current = 0;
      for (size_t i = 0; i < apps.size(); i++) {
        options.push_back(apps[i].title);
        if (apps[i].appPath == SETTINGS.customHomeApp) current = static_cast<int>(i) + 1;
      }
      optionPopup.show(StrId::STR_HOME_LAUNCHER, options, current, [this, apps](const int idx) {
        if (idx <= 0 || idx > static_cast<int>(apps.size())) {
          SETTINGS.customHomeApp[0] = '\0';
        } else {
          strncpy(SETTINGS.customHomeApp, apps[idx - 1].appPath.c_str(), sizeof(SETTINGS.customHomeApp) - 1);
          SETTINGS.customHomeApp[sizeof(SETTINGS.customHomeApp) - 1] = '\0';
        }
        SETTINGS.saveToFile();
        rebuildSettings();
      });
      requestUpdate();
      return;
    }
#endif
#if FREEINK_DEVICE_EEGO_A4
    case SettingAction::CalibrateDisplay: {
      const char* const options[] = {tr(STR_CANCEL), tr(STR_CONFIRM)};
      optionPopup.showMessage(
          tr(STR_EEGO_A4_CALIBRATE_DISPLAY), tr(STR_EEGO_A4_CALIBRATE_DISPLAY_PROMPT), options, 2, 0,
          [this](int selection) {
            if (selection != 1) return;
            // Keep other renders off the panel until the measurement finishes.
            RenderLock lock;
            renderer.clearScreen();
            GUI.drawPopup(renderer, tr(STR_EEGO_A4_CALIBRATING_DISPLAY));
            const auto median = display.calibrateVcom();
            if (median) {
              LOG_INF("SET", "Display calibration saved: VCOM 0x%02X", static_cast<unsigned>(median));
            } else {
              LOG_ERR("SET",
                      "Display calibration failed; previous setting kept. On early failure, check panel response.");
            }
            const char* const done[] = {tr(STR_OK_BUTTON)};
            optionPopup.showMessage(tr(STR_EEGO_A4_CALIBRATE_DISPLAY),
                                    median ? tr(STR_DONE) : tr(STR_ERROR_GENERAL_FAILURE), done, 1, 0, nullptr);
            redrawPopupBackground = true;
          });
      return;
    }
#endif
    default:
      editor.launchSharedAction(setting.action);
      return;
  }
}

void SettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // Content below the GUI.drawHeader band, above the button hints.
  // Pages with a help line (settingHelp) keep a band free for it.
  const bool hasHelp = subCategory == StrId::STR_DICTIONARY_SETTINGS || subCategory == StrId::STR_CAT_LIGHT_SCHEDULE;
  const int helpBand = hasHelp ? SettingRowEditor::helpBandHeight(renderer) : 0;
  screen.setContentMarginFromScreen(fullWidthContentMargin(metrics.buttonHintsHeight + helpBand));

  // rowItems_ (label/actionValue) was built by rebuildRowItems(); only the
  // live value text needs refreshing here, by assigning into the existing
  // rowValues_ strings (no vector growth).
  // The style the list draws values in (props.valueText is left to the theme).
  fui::TextStyle valueStyle = screen.theme().smallText;
  valueStyle.maxLines = 1;
  const auto maxValueWidth = static_cast<int16_t>(renderer.getScreenWidth() * MAX_VALUE_WIDTH_PERCENT / 100);
  for (size_t i = 0; i < settings.size(); i++) {
    const auto& setting = settings[i];
    const auto labels = setting.enumLabels();
    const bool checkbox = setting.type == SettingType::TOGGLE ||
                          (setting.type == SettingType::ENUM && setting.enumStringValues.empty() &&
                           labels.size() == 2 && labels[0] == StrId::STR_STATE_OFF && labels[1] == StrId::STR_STATE_ON);
    if (setting.action == SettingAction::Plugins) {
      rowValues_[i].clear();
      GUI.setCheckboxRow(rowItems_[i], SETTINGS.pluginsEnabled != 0);
    } else if (checkbox && (setting.valuePtr || setting.valueGetter)) {
      const bool checked = setting.valuePtr ? SETTINGS.*(setting.valuePtr) != 0 : setting.valueGetter() != 0;
      rowValues_[i].clear();
      GUI.setCheckboxRow(rowItems_[i], checked);
    } else {
      rowValues_[i] = SettingRowEditor::valueText(setting);
      fitValueWidth(screen.target(), valueStyle, maxValueWidth, rowValues_[i]);
      rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
    }
  }

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.valueInset = 8;     // air between the value and the row edge
  applySwitchStyle(props);  // pill switches, as everywhere else
  // Touch uses the standard list sizing, as in Bluetooth; buttons keep compact labels.
  // maxLines also marks smallText as explicit so the list does not replace it with bodyText.
  props.labelText = mappedInput.hasTouch() ? screen.theme().bodyText : screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}

void SettingsActivity::drawFooter() {
  const int selected = nav.selected;
  const bool picker =
      selected >= 0 && selected < static_cast<int>(settings.size()) &&
      ((settings[selected].type == SettingType::ACTION && settings[selected].action != SettingAction::Plugins) ||
       settings[selected].nameId == StrId::STR_TIME_TO_SLEEP);
  // A row with a value but no setter (the dictionary status rows) does nothing on Confirm, so it
  // gets no hint.
  const bool readOnly = selected >= 0 && selected < static_cast<int>(settings.size()) &&
                        settings[selected].type == SettingType::ENUM && !settings[selected].valuePtr &&
                        settings[selected].valueGetter && !settings[selected].valueSetter;
  const char* confirmLabel = readOnly ? "" : picker ? tr(STR_SELECT) : tr(STR_TOGGLE);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  SettingRowEditor::drawHelp(renderer, settings, UITheme::getInstance().getMetrics().buttonHintsHeight);
}

void SettingsActivity::render(RenderLock&& lock) {
  if (std::exchange(redrawPopupBackground, false) && optionPopup.isActive()) {
    renderer.clearScreen();
    drawChrome();
    renderUi();
  }
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}
