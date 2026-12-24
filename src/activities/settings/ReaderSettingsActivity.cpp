#include "ReaderSettingsActivity.h"

#include <BoardConfig.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "AboutActivity.h"
#include "ButtonRemapActivity.h"
#include "ClearCacheActivity.h"
#include "ClockSettingsActivity.h"
#include "CrossPointSettings.h"
#include "DictionaryDownloadActivity.h"
#include "EnumSettingPopup.h"
#include "FontDownloadActivity.h"
#include "HomeButtonSettingsActivity.h"
#include "KOReaderSettingsActivity.h"
#include "KeyboardLayoutsActivity.h"
#include "LanguageSelectActivity.h"
#include "MappedInputManager.h"
#include "OpdsServerListActivity.h"
#include "OtaUpdateActivity.h"
#include "SdCardFontSystem.h"
#include "SdFirmwareUpdateActivity.h"
#include "SettingsList.h"
#include "SilentRestart.h"
#include "StatusBarSettingsActivity.h"
#include "TextProfileMenuActivity.h"
#include "TextSettingsActivity.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/plugins/PluginCatalogActivity.h"
#include "activities/util/IntervalSelectionActivity.h"
#include "components/HomeTabBar.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"

namespace fui = freeink::ui;

void ReaderSettingsActivity::saveSettings() {
  // Reader Settings keeps the EPUB, laid-out page and SD fonts resident. A font
  // preview can leave less contiguous heap than settings JSON needs, so reclaim
  // renderer-owned font tables before serializing. The reader restores them when
  // the settings activity returns.
  // Under the render lock: a render in progress reads glyphs from these caches, and freeing them
  // under it corrupts the heap.
  if (finishOnBack) {
    RenderLock lock;
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  }
  SETTINGS.saveToFile();
}

void ReaderSettingsActivity::rebuildSettingsLists() {
  displaySettings.clear();
  readerSettings.clear();
  controlsSettings.clear();
  systemSettings.clear();
  submenuSettings.clear();

  // Pick up any fonts uploaded/deleted over the web server since the last
  // reader activity ran — otherwise the font-family picker shows stale list.
  sdFontSystem.refreshIfDirty();

  // Japanese and Chinese books use their own dictionary flow, so omit the regular picker there.
  std::vector<DictionaryEntry> dictionaries;
  const bool cjkBook = bookScript != CjkScript::None;
  const bool dictionaryPage = submenuCategory == StrId::STR_DICTIONARY_SETTINGS;
  if (!cjkBook && dictionaryPage) DictionaryRegistry::discover(dictionaries);

  // Reader-launched settings lock the UI to one category while the book remains
  // resident. Avoid materializing every web/device setting in that low-heap path.
  // finishOnBack narrows the build to the one category on screen. The Library sub-screen sets it
  // too (so Back pops to Settings rather than Home), but its category is not a tab, so name it
  // directly instead of indexing categoryNames.
  const StrId categoryFilter = dictionaryPage ? StrId::STR_CAT_READER
                               : isSubmenu()  ? submenuCategory
                               : finishOnBack ? categoryNames[selectedCategoryIndex]
                                              : StrId::STR_NONE_OPT;
  auto settings = getSettingsList(&sdFontSystem.registry(), &dictionaries, categoryFilter,
                                  /*includeTextSettingsEntries=*/!finishOnBack, dictionaryLanguage, finishOnBack);
  if (dictionaryPage) {
    submenuSettings.reserve(3);  // Word Lookup Font Size, Mining, and the dictionary for a non-CJK book
  } else if (finishOnBack && !isSubmenu()) {
    switch (selectedCategoryIndex) {
      case 0:
        displaySettings.reserve(settings.size() + 2);
        break;
      case 1:
        readerSettings.reserve(settings.size() + 4);
        break;
      case 2:
        controlsSettings.reserve(settings.size() + 3);
        break;
      case 3:
        systemSettings.reserve(settings.size() + 9);
        break;
    }
  }

  for (auto& setting : settings) {
    if (hideMangaOnlySettings && setting.valuePtr == &CrossPointSettings::rotateMangaPanels) {
      continue;
    }
    // home_button::isSetting: the home-button shortcut targets are configured from their own
    // screen, not listed as ordinary rows.
    if (setting.category == StrId::STR_NONE_OPT || home_button::isSetting(setting.valuePtr)) continue;
    // A board with a home key configures that menu from its own screen.
    if (BoardConfig::hasHomeKey() && setting.valuePtr == &CrossPointSettings::longPressMenuFunction) continue;
    if (dictionaryPage) {
      if (dictionaryRowOrder(setting) >= 0) submenuSettings.push_back(std::move(setting));
      continue;
    }
    if (setting.category == StrId::STR_CAT_DISPLAY) {
      // The sunlight fading fix is a grayscale-waveform compensation that does
      // not apply on the X4 Pro / X4 Classic (plain OTP waveform, same panels).
      if (setting.valuePtr == &CrossPointSettings::fadingFix &&
          (BoardConfig::isX4Pro() || BoardConfig::isX4Classic())) {
        continue;
      }
      displaySettings.push_back(std::move(setting));
    } else if (setting.category == StrId::STR_CAT_READER) {
      // Settings merged into "Text Settings"
      // (they stay in the shared list for the web settings API)
      if (setting.inTextSettings || dictionaryRowOrder(setting) >= 0) continue;
      // Manga pages ARE images -- the Display/Placeholder/Suppress image rendering mode has
      // nothing to render for a manga book, so it's hidden along with Text Settings below.
      if (mangaMode && setting.nameId == StrId::STR_IMAGES) continue;
      readerSettings.push_back(std::move(setting));
    } else if (setting.category == StrId::STR_CAT_CONTROLS) {
      controlsSettings.push_back(std::move(setting));
    } else if (setting.category == StrId::STR_CAT_SYSTEM) {
      systemSettings.push_back(std::move(setting));
    } else if (setting.category == submenuCategory) {
      // Two rows mean nothing while the cover grid is the active view, so they are hidden with
      // it -- alongside the Rebuild action below. Use Book Metadata only feeds the CLX1 index the
      // CrossPoint list view builds; the cover grid keeps its own (covers.idx) and reads titles
      // from the book as it scans. Clear Read Books acts on the recents store, which is the list
      // view's Recent tab; the grid lists every book the card scan finds, so a book dropped from
      // recents is simply found again and the setting has no visible effect there.
      if ((setting.valuePtr == &CrossPointSettings::libraryUseMetadata ||
           setting.valuePtr == &CrossPointSettings::removeReadBooksFromRecents) &&
          SETTINGS.libraryView != CrossPointSettings::LIBRARY_VIEW_LIST) {
        continue;
      }
      submenuSettings.push_back(std::move(setting));
    }
  }

  // Append device-only ACTION items
  // Rebuild sits directly under the view picker rather than at the end of the list. It rebuilds
  // the CLX1 index, so it is offered only when that index is what the Library entry opens.
  if (submenuCategory == StrId::STR_CAT_LIBRARY && !submenuSettings.empty() &&
      SETTINGS.libraryView == CrossPointSettings::LIBRARY_VIEW_LIST) {
    submenuSettings.insert(submenuSettings.begin() + 1,
                           SettingInfo::Action(StrId::STR_LIBRARY_REBUILD, SettingAction::RebuildLibraryIndex));
  }
  if (!isSubmenu() && (!finishOnBack || selectedCategoryIndex == 0)) {
    displaySettings.insert(displaySettings.begin(),
                           SettingInfo::Action(StrId::STR_CAT_SLEEP, SettingAction::SleepSettings));
    displaySettings.insert(displaySettings.begin(),
                           SettingInfo::Action(StrId::STR_CAT_LIBRARY, SettingAction::LibrarySettings));
  }
  // Controls action rows, in display order above the toggles: the sub-screens first, then the
  // per-board button configurators. Inserted at begin() in reverse so the list reads this way.
  if (!finishOnBack || selectedCategoryIndex == 2) {
    if (BoardConfig::hasHomeKey()) {
      controlsSettings.insert(controlsSettings.begin(),
                              SettingInfo::Action(StrId::STR_HOME_BUTTON, SettingAction::HomeButton));
    }
    if (BoardConfig::hasTouch()) {
      controlsSettings.insert(controlsSettings.begin(),
                              SettingInfo::Action(StrId::STR_TAP_ZONES, SettingAction::TapZones));
    } else {
      controlsSettings.insert(controlsSettings.begin(),
                              SettingInfo::Action(StrId::STR_REMAP_FRONT_BUTTONS, SettingAction::RemapFrontButtons));
    }
    if (!isSubmenu()) {
      controlsSettings.insert(controlsSettings.begin(),
                              SettingInfo::Action(StrId::STR_CAT_SHORTCUTS, SettingAction::ShortcutsSettings));
    }
  }
  if (!finishOnBack || selectedCategoryIndex == 3) {
    systemSettings.push_back(SettingInfo::Action(StrId::STR_ABOUT, SettingAction::About));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_WIFI_NETWORKS, SettingAction::Network));
    // Offered on every board, unlike upstream, which shows it only where the RTC probe
    // found hardware. Matcha keeps a real system clock without a DS3231 (restoreSystemTime
    // plus an NTP resync on every WiFi connect), and the zone picked here is what decides
    // reading-stats day boundaries -- see the localtime_r call in ReaderUtils. Gating the
    // screen on an RTC would pin an X4 to UTC and log evening sessions against tomorrow.
    systemSettings.push_back(SettingInfo::Action(StrId::STR_CLOCK, SettingAction::ClockSettings));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_KOREADER_SYNC, SettingAction::KOReaderSync));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_OPDS_SERVERS, SettingAction::OPDSBrowser));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_CLEAR_READING_CACHE, SettingAction::ClearCache));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_LANGUAGE, SettingAction::Language));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_KEYBOARD_LAYOUTS, SettingAction::KeyboardLayouts));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_PLUGINS, SettingAction::Plugins));
    // Firmware updates last: they replace the running image, so they sit apart from the settings
    // above rather than next to them. OTA fetches this board's own release asset (see
    // OtaUpdater); boards whose asset isn't published yet just report no update available.
    systemSettings.push_back(SettingInfo::Action(StrId::STR_CHECK_UPDATES, SettingAction::CheckForUpdates));
    systemSettings.push_back(SettingInfo::Action(StrId::STR_SD_FIRMWARE_UPDATE, SettingAction::SdFirmwareUpdate));
  }
  if (!finishOnBack || selectedCategoryIndex == 1) {
    // Text Settings (font/margin/line-layout) has nothing to apply to manga, whose pages are
    // pre-rendered images -- hidden along with STR_IMAGES above, leaving Rotate Panels/Reading
    // Orientation/Customise Status Bar as the manga Reader Settings screen.
    if (!mangaMode) {
      readerSettings.insert(readerSettings.begin(),
                            SettingInfo::Action(StrId::STR_TEXT_SETTINGS, SettingAction::TextSettings));
    }
    // Book Language: for any text book, since its point is a book whose tag is wrong or missing
    // (a Chinese EPUB tagged en gets no lookup, no CJK font and no vertical text until re-tagged).
    if (!mangaMode && finishOnBack && languageState >= 0) {
      readerSettings.insert(readerSettings.begin() + 1,
                            SettingInfo::DynamicEnum(
                                StrId::STR_BOOK_LANGUAGE,
                                {StrId::STR_BOOK_LANG_AUTO, StrId::STR_BOOK_LANG_JA, StrId::STR_BOOK_LANG_ZH_HANS,
                                 StrId::STR_BOOK_LANG_ZH_HANT, StrId::STR_BOOK_LANG_YUE},
                                [this] { return static_cast<uint8_t>(languageState); },
                                [this](const uint8_t v) {
                                  languageState = static_cast<int8_t>(v % cjk::LANGUAGE_CHOICE_COUNT);
                                  return true;
                                },
                                nullptr, StrId::STR_CAT_READER));
    }
    // Below Text Settings and Book Language, as Settings lists it below Text Settings.
    const int dictionaryAt = (mangaMode ? 0 : 1) + (!mangaMode && finishOnBack && languageState >= 0 ? 1 : 0);
    readerSettings.insert(readerSettings.begin() + dictionaryAt,
                          SettingInfo::Action(StrId::STR_DICTIONARY_SETTINGS, SettingAction::DictionarySettings));
    // No STR_MANAGE_FONTS entry here: it lives at the bottom of the font list inside Text
    // Settings, where the pre-1.5.0 picker had it. Upstream moved it up when it replaced
    // FontSelectionActivity; that costs the "this font is missing -> install it" shortcut.
    readerSettings.push_back(SettingInfo::Action(StrId::STR_CUSTOMISE_STATUS_BAR, SettingAction::CustomiseStatusBar));
  }

  // In the order Settings shows them.
  if (dictionaryPage) {
    std::sort(submenuSettings.begin(), submenuSettings.end(),
              [](const SettingInfo& a, const SettingInfo& b) { return dictionaryRowOrder(a) < dictionaryRowOrder(b); });
  }

  // Update currentSettings pointer and count for the active category
  if (isSubmenu()) {
    currentSettings = &submenuSettings;
    settingsCount = static_cast<int>(currentSettings->size());
    rebuildRowItems();
    return;
  }
  switch (selectedCategoryIndex) {
    case 0:
      currentSettings = &displaySettings;
      break;
    case 1:
      currentSettings = &readerSettings;
      break;
    case 2:
      currentSettings = &controlsSettings;
      break;
    case 3:
      currentSettings = &systemSettings;
      break;
  }
  settingsCount = static_cast<int>(currentSettings->size());
  rebuildRowItems();
}

void ReaderSettingsActivity::onEnter() {
  UiTabListActivity::onEnter();

  // Start on the requested category (0 unless a caller like the reader menu asks otherwise).
  // Ring position 0 is the tab bar; embedded mode locks the category, so it opens on the first
  // row instead.
  selectedCategoryIndex = std::clamp(initialCategory, 0, categoryCount - 1);
  if (finishOnBack) activeNav().selected = 1;
  editor.beginQuickResumeSync();

  rebuildSettingsLists();
}

void ReaderSettingsActivity::selectCategory(const int categoryIndex) {
  selectedCategoryIndex = categoryIndex;
  if (isSubmenu()) {
    currentSettings = &submenuSettings;
    settingsCount = static_cast<int>(currentSettings->size());
    rebuildRowItems();
    return;
  }
  switch (selectedCategoryIndex) {
    case 0:
      currentSettings = &displaySettings;
      break;
    case 1:
      currentSettings = &readerSettings;
      break;
    case 2:
      currentSettings = &controlsSettings;
      break;
    case 3:
      currentSettings = &systemSettings;
      break;
  }
  settingsCount = static_cast<int>(currentSettings->size());
  activeNav().top = 0;  // category switches start the list at the top (no per-tab memory here)
  rebuildRowItems();
}

// Rebuilds rowValues_/rowItems_ (label + actionValue) for *currentSettings.
// Structural — call only when the active category or a category's setting
// list changes, never from buildScreen(), which only refreshes rowValues_
// content and rowItems_[].value pointers in place.
void ReaderSettingsActivity::rebuildRowItems() {
  const auto& settings = *currentSettings;
  rowValues_.assign(settings.size(), std::string());
  rowItems_.clear();
  rowItems_.reserve(settings.size());
  for (size_t i = 0; i < settings.size(); i++) {
    fui::ListItem item;
    item.label = I18N.get(settings[i].nameId);
    item.actionValue = static_cast<int16_t>(i);
    item.enabled = !settingIsReadOnly(settings[i]);
    rowItems_.push_back(item);
  }
}

void ReaderSettingsActivity::onTabAction(const int index) {
  if (optionPopup.isActive()) return;
  selectCategory(index);
  activeNav().selected = 0;  // tab taps land with the tab bar focused
  // The switched-to tab repaints as the selected pill; a flash overlay on top
  // of it just repaints the pill in the focused style.
  app.clearTapFlash();
}

void ReaderSettingsActivity::activateIndex(const int index) {
  if (optionPopup.isActive()) return;
  if (index >= 0 && index < static_cast<int>(rowItems_.size()) && !rowItems_[index].enabled) return;
  (void)index;  // toggleCurrentSetting reads the ring position
  // Most rows repaint a different surface (popup, sub-activity, new value);
  // a lingering tap flash would gray an unrelated element.
  app.clearTapFlash();
  toggleCurrentSetting();
  // Tap-first: a tapped row is not a cursor position. Leaving it focused
  // (inverted) after the tap meant the row stayed black once its sub-screen or
  // popup closed, and Back then had to clear that focus before a second Back
  // left Settings. Hand the focus back to the tab band; the viewport stays put.
  if (mappedInput.hasTouch()) {
    activeNav().selected = 0;
  }
}

void ReaderSettingsActivity::onExit() {
  Activity::onExit();

  UITheme::getInstance().reload();  // Re-apply theme in case it was changed
}

void ReaderSettingsActivity::applyUiSettingChange(uint8_t CrossPointSettings::* valuePtr) {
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

bool ReaderSettingsActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void ReaderSettingsActivity::stepTab(const int direction) {
  // The Library sub-screen has one tab; stepping would wrap onto itself and reset the row.
  if (isSubmenu()) return;
  // Ring position 0 stays on the tab bar; a row selection collapses to the
  // new category's first row (per-tab memory is deliberately not kept here).
  const bool onTabBar = ringPos() == 0;
  selectedCategoryIndex = direction > 0 ? ButtonNavigator::nextIndex(selectedCategoryIndex, categoryCount)
                                        : ButtonNavigator::previousIndex(selectedCategoryIndex, categoryCount);
  selectCategory(selectedCategoryIndex);
  activeNav().selected = onTabBar ? 0 : 1;
  requestUpdate();
}

void ReaderSettingsActivity::navigateButtons() {
  if (!finishOnBack) {
    UiTabListActivity::navigateButtons();
    return;
  }

  // Embedded Reader Settings hides and locks the tab bar, so navigate only
  // the visible rows (ring positions 1..N) instead of landing on hidden 0.
  const int count = listCount();
  if (count <= 0) return;
  buttonNavigator.onNextPress(
      [this, count] { moveRingTo(enabledRingFrom(ButtonNavigator::nextIndex(ringPos() - 1, count) + 1, 1)); });
  buttonNavigator.onPreviousPress(
      [this, count] { moveRingTo(enabledRingFrom(ButtonNavigator::previousIndex(ringPos() - 1, count) + 1, -1)); });
  buttonNavigator.onNextContinuous([this, count] {
    moveRingTo(enabledRingFrom(ButtonNavigator::nextPageIndex(ringPos() - 1, count, activeNav().visibleRows) + 1, 1));
  });
  buttonNavigator.onPreviousContinuous([this, count] {
    moveRingTo(
        enabledRingFrom(ButtonNavigator::previousPageIndex(ringPos() - 1, count, activeNav().visibleRows) + 1, -1));
  });
}

int ReaderSettingsActivity::enabledRingFrom(int ring, const int direction) const {
  const int count = listCount();
  if (count <= 0) return ring;
  for (int checked = 0; checked < count; checked++) {
    const int row = ring - 1;
    if (row < 0 || row >= static_cast<int>(rowItems_.size()) || rowItems_[row].enabled) return ring;
    ring = (direction > 0 ? ButtonNavigator::nextIndex(row, count) : ButtonNavigator::previousIndex(row, count)) + 1;
  }
  return ringPos();
}

bool ReaderSettingsActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    // Confirm on the category tabs is TabRing's (handleTabBarInput runs first).
    if (ringPos() == 0) {
      return true;
    } else {
      const int row = ringPos() - 1;
      if (row >= 0 && row < static_cast<int>(rowItems_.size()) && !rowItems_[row].enabled) return true;
      toggleCurrentSetting();
      requestUpdate();
    }
    return true;
  }

  // Embedded mode finishes on the RELEASE: finishing on the press would leave the release
  // for the activity underneath (the reader), which would treat it as its own Back and exit
  // the book -- the same stray-event trap the reader menu's ignoreNextConfirmRelease guards.
  if (finishOnBack) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      saveSettings();
      // The reader reads Book Language back from a MenuResult; with no such row there is none.
      if (languageState >= 0) {
        MenuResult result;
        result.languageOverride = languageState;
        setResult(result);
      }
      finish();
      return true;
    }
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    if (ringPos() > 0) {
      activeNav().selected = 0;
      requestUpdate();
    } else {
      saveSettings();
      onGoHome();
    }
    return true;
  }

  return false;
}

void ReaderSettingsActivity::commitSettingChange(uint8_t CrossPointSettings::* valuePtr) {
  saveSettings();
  rebuildSettingsLists();
  applyUiSettingChange(valuePtr);
}

void ReaderSettingsActivity::toggleCurrentSetting() {
  mappedInput.resetHomeButtonInput();
  const int selectedSetting = ringPos() - 1;
  if (selectedSetting < 0 || selectedSetting >= settingsCount) {
    return;
  }

  const auto& setting = (*currentSettings)[selectedSetting];
  if (setting.action == SettingAction::InstallDictionary) {
    const char* folder = dictionaryRowFolder(setting.nameId);
    if (!folder) return;
    auto next = makeUniqueNoThrow<DictionaryDownloadActivity>(renderer, mappedInput, folder, setting.nameId);
    if (!next) {
      LOG_ERR("SETTINGS", "OOM: DictionaryDownloadActivity");
      return;
    }
    startActivityForResult(std::move(next), [this](const ActivityResult&) { rebuildSettingsLists(); });
    return;
  }
  // Applied dictionary rows in reader settings are informational: they have a getter but no setter.
  if (setting.valueGetter && !setting.valueSetter) return;

  if (setting.type != SettingType::ACTION) {
    if (editor.editValue(setting) == SettingRowEditor::EditResult::Changed) {
      activeNav().selected = std::min(ringPos(), settingsCount);
    }
    return;
  }

  auto resultHandler = [this](const ActivityResult&) { saveSettings(); };
  switch (setting.action) {
    case SettingAction::LibrarySettings:
    case SettingAction::SleepSettings:
    case SettingAction::ShortcutsSettings:
    case SettingAction::DictionarySettings: {
      // Same screen, one category. finishOnBack so Back returns here rather than to Home.
      const StrId category = setting.action == SettingAction::LibrarySettings      ? StrId::STR_CAT_LIBRARY
                             : setting.action == SettingAction::SleepSettings      ? StrId::STR_CAT_SLEEP
                             : setting.action == SettingAction::DictionarySettings ? StrId::STR_DICTIONARY_SETTINGS
                                                                                   : StrId::STR_CAT_SHORTCUTS;
      // The dictionary rows depend on the book: its script and the dictionary its language picks.
      const bool dictionary = setting.action == SettingAction::DictionarySettings;
      // Opened inside a book too, so a failed allocation must not abort.
      auto next = makeUniqueNoThrow<ReaderSettingsActivity>(
          renderer, mappedInput, /*initialCategory=*/0, /*finishOnBack=*/true,
          dictionary ? bookScript : CjkScript::None, dictionary ? dictionaryLanguage : std::string{},
          /*mangaMode=*/false, /*hideMangaOnlySettings=*/false, category);
      if (!next) {
        LOG_ERR("SETTINGS", "OOM: settings sub-screen");
        break;
      }
      // The sub-screen saves on Back.
      startActivityForResult(std::move(next), [this](const ActivityResult&) { rebuildSettingsLists(); });
      break;
    }
    case SettingAction::TextSettings: {
      // In a book, straight to the book's profile; from Settings, the profile menu.
      std::unique_ptr<Activity> next;
      if (finishOnBack) {
        auto textSettings =
            makeUniqueNoThrow<TextSettingsActivity>(renderer, mappedInput, &sdFontSystem.registry(), bookTextProfile,
                                                    bookScript, bookVerticalText, /*editStoredProfile=*/false, bookRtl);
        if (textSettings) {
          textSettings->setHyphenationPack(hyphenationPack, hyphenationBookPath);
          textSettings->setBookFontOffered(bookFontOffered);
        }
        next = std::move(textSettings);
      } else {
        next = makeUniqueNoThrow<TextProfileMenuActivity>(renderer, mappedInput);
      }
      if (!next) {
        LOG_ERR("SETTINGS", "OOM: text settings");
        break;
      }
      startActivityForResult(std::move(next), [this](const ActivityResult&) {
        saveSettings();
        rebuildSettingsLists();
      });
      break;
    }
    case SettingAction::Plugins:
      if (auto activity = makeUniqueNoThrow<PluginCatalogActivity>(renderer, mappedInput)) {
        startActivityForResult(std::move(activity), resultHandler);
      } else {
        LOG_ERR("SETTINGS", "OOM: PluginCatalogActivity");
      }
      break;
    default:
      editor.launchSharedAction(setting.action);
      break;
  }
}

bool ReaderSettingsActivity::settingIsSwitch(const SettingInfo& setting) {
  if (setting.type == SettingType::TOGGLE) return setting.valuePtr != nullptr || setting.valueGetter != nullptr;
  // A two-value {OFF, ON} enum is a switch wearing an enum's clothes: activateSetting() cycles
  // it in place (only sizes above two reach the popup). Any other pair keeps its words -- the
  // labels are the meaning there (FILENAME/BINARY), which a bare switch would throw away.
  if (setting.type != SettingType::ENUM) return false;
  if (setting.enumValues.size() != 2 || !setting.enumStringValues.empty()) return false;
  return setting.enumValues[0] == StrId::STR_STATE_OFF && setting.enumValues[1] == StrId::STR_STATE_ON;
}

bool ReaderSettingsActivity::settingIsReadOnly(const SettingInfo& setting) {
  // Actions carry no value but do something on Confirm, so they stay enabled; a value row with
  // neither a settings field nor a setter has nothing Confirm could do.
  return setting.type == SettingType::ENUM && setting.valuePtr == nullptr && !setting.valueSetter;
}

bool ReaderSettingsActivity::settingSwitchState(const SettingInfo& setting) {
  if (setting.valuePtr != nullptr) return SETTINGS.*(setting.valuePtr) != 0;
  if (setting.valueGetter) return setting.valueGetter() != 0;
  return false;
}

void ReaderSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // Content below the GUI.drawHeader band, above the button hints.
  // The Dictionary Settings page keeps a band free for the selected row's help line.
  const int helpBand =
      submenuCategory == StrId::STR_DICTIONARY_SETTINGS ? SettingRowEditor::helpBandHeight(renderer) : 0;
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(HomeTabBar::bottomInset() + helpBand), 0});

  // Embedded single-category mode (opened from the reader menu) hides the tab bar: the other
  // categories are not reachable there, and the locked ring never lands on position 0.
  if (!finishOnBack) buildTabBar(screen);

  // rowItems_ (label/actionValue) was built by rebuildRowItems() when the
  // category was last selected/rebuilt; only the live value text needs
  // refreshing here, by assigning into the existing rowValues_ strings (no
  // vector growth) rather than building a new items/values vector on every
  // render.
  const auto& settings = *currentSettings;
  for (size_t i = 0; i < settings.size(); i++) {
    rowItems_[i].toggle = settingIsSwitch(settings[i]);
    if (rowItems_[i].toggle) {
      rowItems_[i].toggleChecked = settingSwitchState(settings[i]);
      rowValues_[i].clear();
      rowItems_[i].value = nullptr;
      continue;
    }
    rowValues_[i] = SettingRowEditor::valueText(settings[i]);
    rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
  }

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.valueInset = 8;  // air between the value and the row edge
  applySwitchStyle(props);
  // Titles match the value's font size (smallText) so both sides of a row
  // read as one unit; labels that still don't fit wrap onto a second line.
  // maxLines=2 also marks the style explicitly set (an all-default smallText
  // fails textStyleUnset and the list would substitute bodyText back); the
  // common fits-on-one-line case takes the renderer's fast path anyway.
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  const fui::Rect listRect = screen.body();
  syncTabListViewport(screen, props);
  screen.list(props);
  // Reader Settings reports the applied dictionary without offering a choice; that row is
  // disabled, and this is what makes it look it.
  thinDisabledRows(renderer, screen, props, listRect, listCount(), activeNav().visibleRows);
}

void ReaderSettingsActivity::drawChrome() {
  const auto pageWidth = renderer.getScreenWidth();
  const auto& metrics = UITheme::getInstance().getMetrics();

  // Header via GUI.drawHeader (already FreeInkUI-themed) for the battery
  // indicator; the rest of the screen renders through the app. No version string: Settings from
  // Home shows it, and here it squeezed "Reader Settings" down to "Reader Se...".
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight},
                 isSubmenu()    ? I18N.get(submenuCategory)
                 : finishOnBack ? tr(STR_READER_SETTINGS)
                                : tr(STR_SETTINGS_TITLE),
                 nullptr, HomeTabBar::showsBackButton(!isSubmenu() && !finishOnBack),
                 // The rule only earns its place once a row has scrolled under it; at the top it
                 // is a second horizontal line stacked on the tab band.
                 activeNav().top > 0 ? 1 : 0);
}

void ReaderSettingsActivity::drawFooter() {
  SettingRowEditor::drawHelp(renderer, *currentSettings, HomeTabBar::bottomInset());
  if (hasTabBar()) {
    UiTabListActivity::drawFooter();
    return;
  }
  const int ring = ringPos();
  // A row with a getter but no setter is informational (the applied-dictionary rows in reader
  // settings): toggleCurrentSetting() returns early on it, so hinting "Toggle" promises an
  // action that does nothing. Upstream has no such rows and so has no label for them.
  const bool readOnlyRow = ring > 0 && (*currentSettings)[ring - 1].type != SettingType::ACTION &&
                           (*currentSettings)[ring - 1].valueGetter && !(*currentSettings)[ring - 1].valueSetter;
  // What Confirm does on this row, as toggleCurrentSetting() decides it: an action row opens a
  // screen, a choice of more than two opens the picker, anything else changes in place.
  const auto rowLabel = [](const SettingInfo& setting) {
    if (setting.type == SettingType::ACTION) return tr(STR_OPEN);
    if (setting.type == SettingType::ENUM) {
      const size_t choices = !setting.enumStringValues.empty() ? setting.enumStringValues.size()
                             : !setting.enumOrder.empty()      ? setting.enumOrder.size()
                                                               : setting.enumValues.size();
      if (choices > 2) return tr(STR_SELECT);
    }
    return tr(STR_TOGGLE);
  };
  const auto confirmLabel = (ring == 0)   ? I18N.get(categoryNames[(selectedCategoryIndex + 1) % categoryCount])
                            : readOnlyRow ? tr(STR_READ_ONLY)
                                          : rowLabel((*currentSettings)[ring - 1]);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void ReaderSettingsActivity::render(RenderLock&& lock) {
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}
