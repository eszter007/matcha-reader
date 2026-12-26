#include "SettingRowEditor.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>

#include "AboutActivity.h"
#include "ButtonRemapActivity.h"
#include "ClearCacheActivity.h"
#include "ClockSettingsActivity.h"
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
#include "TapZonesSettingsActivity.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/IntervalSelectionActivity.h"
#include "components/OptionPopup.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/NightLight.h"
#include "util/StatsDay.h"
#include "util/TaskWatchdog.h"

SettingRowEditor::EditResult SettingRowEditor::editValue(const SettingInfo& setting) {
  const bool sleepScreenChanged = setting.valuePtr == &CrossPointSettings::sleepScreen;
  const bool quickResumeTimeoutChanged = setting.valuePtr == &CrossPointSettings::quickResumeSleepScreen;

  if (setting.nameId == StrId::STR_TIME_TO_SLEEP) {
    openSleepTimeoutPicker();
    return EditResult::Opened;
  }
#if FREEINK_CAP_FRONTLIGHT
  if (openLightSchedulePicker(setting)) return EditResult::Opened;
#endif

  if (setting.type == SettingType::TOGGLE && setting.valuePtr != nullptr) {
    // Toggle the boolean value using the member pointer
    const bool currentValue = SETTINGS.*(setting.valuePtr);
    SETTINGS.*(setting.valuePtr) = !currentValue;
  } else if (setting.type == SettingType::ENUM && setting.valuePtr != nullptr) {
    const auto valuePtr = setting.valuePtr;
    if (editEnumSetting(popup, setting, [this, valuePtr, sleepScreenChanged, quickResumeTimeoutChanged] {
          syncQuickResumeTimeoutForSleepScreen(sleepScreenChanged, quickResumeTimeoutChanged);
          host.commitSettingChange(valuePtr);
        })) {
      activity.requestUpdate();
      return EditResult::Opened;
    }
  } else if (setting.type == SettingType::ENUM && setting.valueGetter && setting.valueSetter) {
    // StrId labels honour enumOrder (the values offered, in order); string labels are all offered.
    const auto labels = setting.orderedEnumLabels();
    const uint8_t totalValues = setting.enumStringValues.empty()
                                    ? static_cast<uint8_t>(labels.size())
                                    : static_cast<uint8_t>(setting.enumStringValues.size());
    const uint8_t cur = setting.valueGetter();
    const auto order = setting.enumStringValues.empty() ? setting.enumOrder : std::vector<uint8_t>();
    const uint8_t curSlot = SettingInfo::slotFromStored(order, cur);
    if (totalValues > 2) {
      const auto valueSetter = setting.valueSetter;
      auto onSelect = [this, valueSetter, order, sleepScreenChanged, quickResumeTimeoutChanged](int slot) {
        valueSetter(SettingInfo::storedFromSlot(order, static_cast<uint8_t>(slot)));
        syncQuickResumeTimeoutForSleepScreen(sleepScreenChanged, quickResumeTimeoutChanged);
        host.commitSettingChange(nullptr);
      };
      if (!setting.enumStringValues.empty()) {
        popup.show(setting.nameId, setting.enumStringValues, cur, std::move(onSelect));
      } else {
        popup.show(setting.nameId, labels.data(), static_cast<int>(labels.size()), curSlot, std::move(onSelect));
      }
      activity.requestUpdate();
      return EditResult::Opened;
    }
    if (totalValues > 0) {
      setting.valueSetter(SettingInfo::storedFromSlot(order, static_cast<uint8_t>((curSlot + 1) % totalValues)));
    }
  } else if (setting.type == SettingType::VALUE && setting.valuePtr != nullptr) {
    const int8_t currentValue = SETTINGS.*(setting.valuePtr);
    if (currentValue + setting.valueRange.step > setting.valueRange.max) {
      SETTINGS.*(setting.valuePtr) = setting.valueRange.min;
    } else {
      SETTINGS.*(setting.valuePtr) = currentValue + setting.valueRange.step;
    }
  } else {
    return EditResult::NotEditable;
  }

  syncQuickResumeTimeoutForSleepScreen(sleepScreenChanged, quickResumeTimeoutChanged);
  host.commitSettingChange(setting.valuePtr);
  return EditResult::Changed;
}

bool SettingRowEditor::launchSharedAction(const SettingAction action) {
  auto resultHandler = [this](const ActivityResult&) { host.saveSettings(); };
  const auto open = [this](std::unique_ptr<Activity> next, ActivityResultHandler handler) {
    if (!next) {
      LOG_ERR("SETTINGS", "OOM: settings sub-screen");
      return;
    }
    activity.startActivityForResult(std::move(next), std::move(handler));
  };
  auto rebuildOnReturn = [this](const ActivityResult&) { host.commitSettingChange(nullptr); };

  switch (action) {
#if FREEINK_CAP_TOUCH  // the touch controller reports the Home key
    case SettingAction::HomeButton:
      open(makeUniqueNoThrow<HomeButtonSettingsActivity>(renderer, mappedInput, home_button::SCREEN),
           [this](const ActivityResult&) { activity.requestUpdate(); });
      return true;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    case SettingAction::ShortcutButton:
      open(makeUniqueNoThrow<HomeButtonSettingsActivity>(renderer, mappedInput, shortcut_button::SCREEN),
           [this](const ActivityResult&) { activity.requestUpdate(); });
      return true;
#endif
    case SettingAction::TapZones:
      open(makeUniqueNoThrow<TapZonesSettingsActivity>(renderer, mappedInput),
           [this](const ActivityResult&) { activity.requestUpdate(); });
      return true;
#endif
    case SettingAction::RemapFrontButtons:
      open(makeUniqueNoThrow<ButtonRemapActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::CustomiseStatusBar:
      open(makeUniqueNoThrow<StatusBarSettingsActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::ClockSettings:
      if (auto next = makeUniqueNoThrow<ClockSettingsActivity>(renderer, mappedInput)) {
        activity.startActivityForResult(std::move(next), resultHandler);
      } else {
        LOG_ERR("SETTINGS", "OOM: ClockSettingsActivity");
      }
      return true;
    case SettingAction::KOReaderSync:
      open(makeUniqueNoThrow<KOReaderSettingsActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::OPDSBrowser:
      open(makeUniqueNoThrow<OpdsServerListActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::Network: {
      auto next = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput, false);
      if (!next) {
        LOG_ERR("SETTINGS", "OOM: WifiSelectionActivity");
        return true;
      }
      activity.startActivityForResult(std::move(next), [](const ActivityResult&) {
        SETTINGS.saveToFile();
        // Every other WiFi consumer hands the radio to a session it owns;
        // these rows only save credentials, so nothing here would ever
        // release the driver's heap. The scan alone brings it up, so tear
        // down whether or not the user joined a network.
        if (WiFi.getMode() == WIFI_MODE_NULL) return;
        WiFi.disconnect(false);
        delay(30);
        // Unlike the onExit() teardowns, this runs from the loop task with
        // no lock held; the restart popup paints straight to the panel.
        RenderLock lock;
        silentRestartToSettings();
      });
      return true;
    }
    case SettingAction::RebuildLibraryIndex:
      rebuildLibraryIndex();
      return true;
    case SettingAction::ClearCache:
      open(makeUniqueNoThrow<ClearCacheActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::CheckForUpdates:
      open(makeUniqueNoThrow<OtaUpdateActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::SdFirmwareUpdate:
      open(makeUniqueNoThrow<SdFirmwareUpdateActivity>(renderer, mappedInput), resultHandler);
      return true;
    case SettingAction::DownloadFonts: {
      auto fontDownload = makeUniqueNoThrow<FontDownloadActivity>(renderer, mappedInput);
      if (!fontDownload) {
        LOG_ERR("SETTINGS", "OOM: font download screen");
        return true;
      }
      activity.startActivityForResult(std::move(fontDownload), rebuildOnReturn);
      return true;
    }
    case SettingAction::Language:
      // Row labels are translated once when the rows are built and don't
      // re-run on Pop (see ActivityManager::loop()), so a language switch
      // needs an explicit rebuild here rather than the generic resultHandler.
      open(makeUniqueNoThrow<LanguageSelectActivity>(renderer, mappedInput), rebuildOnReturn);
      return true;
    case SettingAction::KeyboardLayouts:
      if (auto next = makeUniqueNoThrow<KeyboardLayoutsActivity>(renderer, mappedInput)) {
        activity.startActivityForResult(std::move(next), nullptr);
      } else {
        LOG_ERR("SETTINGS", "OOM: KeyboardLayoutsActivity");
      }
      return true;
    case SettingAction::About:
      if (auto next = makeUniqueNoThrow<AboutActivity>(renderer, mappedInput)) {
        activity.startActivityForResult(std::move(next), nullptr);
      } else {
        LOG_ERR("SETTINGS", "OOM: AboutActivity");
      }
      return true;
    case SettingAction::None:
      return true;
    default:
      return false;
  }
}

void SettingRowEditor::rebuildLibraryIndex() {
  // Prevent SD-backed fonts from opening a second reader while EPUB metadata is scanned.
  // Keep the popup static because an e-ink refresh per folder would dominate the rebuild.
  RenderLock lock(activity);
  GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));

  library::BuildStats stats;
  const bool ok = library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0);
  if (ok) {
    LOG_INF("LIB", "rebuild: %u books (%u new, %u renamed, %u removed, %u enriched) in %ums",
            static_cast<unsigned>(stats.books), static_cast<unsigned>(stats.added),
            static_cast<unsigned>(stats.renamed), static_cast<unsigned>(stats.removed),
            static_cast<unsigned>(stats.enriched), static_cast<unsigned>(stats.walkMs));
    if (stats.dedupDegraded) LOG_ERR("LIB", "rebuild completed without duplicate detection");
  } else {
    LOG_ERR("LIB", "index rebuild failed");
  }

  GUI.drawPopup(renderer, ok ? tr(STR_LIBRARY_REBUILD_DONE) : tr(STR_LIBRARY_REBUILD_FAILED));
  delay(1200);
  activity.requestUpdate(true);
}

void SettingRowEditor::beginQuickResumeSync() {
  preserveQuickResumeTimeoutOn =
      SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT;
  quickResumeTimeoutAutoEnabled = false;
  syncQuickResumeTimeoutForSleepScreen(/*sleepScreenChanged=*/true, /*quickResumeTimeoutChanged=*/false);
}

void SettingRowEditor::syncQuickResumeTimeoutForSleepScreen(bool sleepScreenChanged, bool quickResumeTimeoutChanged) {
  if (quickResumeTimeoutChanged) {
    preserveQuickResumeTimeoutOn =
        SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT;
    quickResumeTimeoutAutoEnabled = false;
  }

  if (SETTINGS.sleepScreen == CrossPointSettings::SLEEP_SCREEN_MODE::QUICK_RESUME) {
    if (SETTINGS.quickResumeSleepScreen != CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT) {
      SETTINGS.quickResumeSleepScreen = CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT;
      quickResumeTimeoutAutoEnabled = !preserveQuickResumeTimeoutOn;
    } else if (sleepScreenChanged && !preserveQuickResumeTimeoutOn) {
      quickResumeTimeoutAutoEnabled = true;
    }
    return;
  }

  if (sleepScreenChanged && quickResumeTimeoutAutoEnabled && !preserveQuickResumeTimeoutOn) {
    SETTINGS.quickResumeSleepScreen = CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_NEVER;
    quickResumeTimeoutAutoEnabled = false;
  }
}

void SettingRowEditor::openDayStartPicker() {
  // 96 times; the popup keeps them until this page closes.
  std::vector<std::string> labels;
  labels.reserve(CrossPointSettings::QUARTER_HOURS_PER_DAY);
  char time[8];
  for (uint8_t i = 0; i < CrossPointSettings::QUARTER_HOURS_PER_DAY; i++) {
    statsday::formatQuarter(i, time, sizeof(time));
    labels.emplace_back(time);
  }
  popup.show(StrId::STR_CUSTOM_TIME, std::move(labels), SETTINGS.statsDayStartQuarter, [this](const int index) {
    SETTINGS.statsDayStartQuarter = static_cast<uint8_t>(index);
    host.commitSettingChange(&CrossPointSettings::statsDayStartQuarter);
  });
  activity.requestUpdate();
}

void SettingRowEditor::openSleepTimeoutPicker() {
  activity.startActivityForResult(
      makeUniqueNoThrow<IntervalSelectionActivity>(
          renderer, mappedInput, "SleepTimeoutInterval", StrId::STR_TIME_TO_SLEEP, SETTINGS.sleepTimeoutMinutes,
          CrossPointSettings::MIN_SLEEP_TIMEOUT_MINUTES, CrossPointSettings::MAX_SLEEP_TIMEOUT_MINUTES, 1, 5,
          StrId::STR_SLEEP_TIMER_VALUE_FORMAT, false, StrId::STR_SLEEP_NEVER),
      [this](const ActivityResult& result) {
        if (!result.isCancelled) {
          SETTINGS.sleepTimeoutMinutes = static_cast<uint8_t>(std::get<IntervalResult>(result.data).value);
          host.saveSettings();
        }
        activity.requestUpdate();
      });
}

#if FREEINK_CAP_FRONTLIGHT
bool SettingRowEditor::openLightSchedulePicker(const SettingInfo& setting) {
  const auto valuePtr = setting.valuePtr;
  const bool timeRow =
      valuePtr == &CrossPointSettings::nightLightStart || valuePtr == &CrossPointSettings::nightLightEnd;
  if (timeRow) {
    // 48 times; the popup keeps them until this page closes.
    std::vector<std::string> labels;
    labels.reserve(nightlight::HALF_HOURS_PER_DAY);
    char time[12];
    for (uint8_t i = 0; i < nightlight::HALF_HOURS_PER_DAY; i++) {
      nightlight::formatHalfHour(i, time, sizeof(time));
      labels.emplace_back(time);
    }
    popup.show(setting.nameId, std::move(labels), SETTINGS.*valuePtr, [this, valuePtr](const int index) {
      SETTINGS.*valuePtr = static_cast<uint8_t>(index);
      host.commitSettingChange(valuePtr);
    });
    activity.requestUpdate();
    return true;
  }
  if (valuePtr == &CrossPointSettings::nightLightBrightness || valuePtr == &CrossPointSettings::nightLightWarmth) {
    auto picker = makeUniqueNoThrow<IntervalSelectionActivity>(
        renderer, mappedInput, "NightLightLevel", setting.nameId, SETTINGS.*valuePtr, setting.valueRange.min,
        setting.valueRange.max, setting.valueRange.step, 10, StrId::STR_PERCENT_VALUE_FORMAT);
    if (!picker) {
      LOG_ERR("SET", "OOM: light level picker");
      return true;
    }
    activity.startActivityForResult(std::move(picker), [this, valuePtr](const ActivityResult& result) {
      if (!result.isCancelled) {
        SETTINGS.*valuePtr = static_cast<uint8_t>(std::get<IntervalResult>(result.data).value);
        host.commitSettingChange(valuePtr);
      }
      activity.requestUpdate();
    });
    return true;
  }
  return false;
}
#endif

int SettingRowEditor::helpBandHeight(const GfxRenderer& renderer) {
  return renderer.getLineHeight(SMALL_FONT_ID) + UITheme::getInstance().getMetrics().verticalSpacing;
}

void SettingRowEditor::drawHelp(const GfxRenderer& renderer, const std::vector<SettingInfo>& rows,
                                const int footerHeight) {
  StrId help = StrId::STR_NONE_OPT;
  for (size_t i = 0; i < rows.size() && help == StrId::STR_NONE_OPT; i++) help = settingHelp(rows[i]);
  if (help == StrId::STR_NONE_OPT) return;
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  GUI.drawHelpText(renderer,
                   Rect{0, renderer.getScreenHeight() - footerHeight - helpBandHeight(renderer),
                        renderer.getScreenWidth(), lineHeight},
                   I18N.get(help));
}

std::string SettingRowEditor::valueText(const SettingInfo& setting) {
  if (setting.action == SettingAction::HomeButton) return tr(STR_CONFIGURE);
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  if (setting.action == SettingAction::ShortcutButton) return tr(STR_CONFIGURE);
#endif
  if (setting.action == SettingAction::InstallDictionary && setting.valueGetter) {
    const uint8_t value = setting.valueGetter();
    return value < setting.enumValues.size() ? I18N.get(setting.enumValues[value]) : "";
  }
  if (setting.action == SettingAction::StatsDayStart) {
    char text[8];
    statsday::formatQuarter(SETTINGS.statsDayStartQuarter, text, sizeof(text));
    return text;
  }
  if (setting.action == SettingAction::UiFont) {
    const char* name = sdFontSystem.activeUiFontName();
    return name[0] == '\0' ? tr(STR_DEFAULT_VALUE) : name;
  }
#if CROSSPOINT_DESSEN_APPS
  if (setting.action == SettingAction::HomeApp) {
    std::string name = SETTINGS.customHomeApp;  // ".../<plugin>/app.bin"
    if (name.empty()) return tr(STR_DEFAULT_VALUE);
    name.resize(std::min(name.rfind('/'), name.size()));
    return name.substr(name.rfind('/') + 1);
  }
#endif
#if FREEINK_CAP_FRONTLIGHT
  if (setting.action == SettingAction::LightSchedule) {
    char summary[48];
    nightlight::formatSummary(summary, sizeof(summary));
    return summary;
  }
#endif
  if (setting.type == SettingType::ENUM && setting.valuePtr != nullptr) {
    // Guard like the valueGetter branch below: a corrupt/migrated settings
    // byte must not index past the enum table.
    const uint8_t value = SETTINGS.*(setting.valuePtr);
    const auto enumLabels = setting.enumLabels();
    if (value >= enumLabels.size()) return "";
    return I18N.get(enumLabels[value]);
  }
  if (setting.type == SettingType::ENUM && setting.valueGetter) {
    const uint8_t value = setting.valueGetter();
    if (!setting.enumStringValues.empty() && value < setting.enumStringValues.size()) {
      return setting.enumStringValues[value];
    }
    const auto enumLabels = setting.enumLabels();
    if (value < enumLabels.size()) {
      return I18N.get(enumLabels[value]);
    }
    return "";
  }
  if (setting.type == SettingType::VALUE && setting.valuePtr != nullptr) {
    if (setting.nameId == StrId::STR_TIME_TO_SLEEP) {
      if (SETTINGS.sleepTimeoutMinutes >= CrossPointSettings::SLEEP_TIMEOUT_NEVER_MINUTES) {
        return tr(STR_SLEEP_NEVER);
      }
      char valueBuffer[32];
      snprintf(valueBuffer, sizeof(valueBuffer), tr(STR_SLEEP_TIMER_VALUE_FORMAT),
               static_cast<unsigned int>(SETTINGS.*(setting.valuePtr)));
      return valueBuffer;
    }
    const uint8_t value = SETTINGS.*(setting.valuePtr);
#if FREEINK_CAP_FRONTLIGHT
    if (setting.valuePtr == &CrossPointSettings::nightLightStart ||
        setting.valuePtr == &CrossPointSettings::nightLightEnd) {
      char time[12];
      nightlight::formatHalfHour(value, time, sizeof(time));
      return time;
    }
    if (setting.valuePtr == &CrossPointSettings::nightLightBrightness ||
        setting.valuePtr == &CrossPointSettings::nightLightWarmth) {
      char percent[8];
      snprintf(percent, sizeof(percent), tr(STR_PERCENT_VALUE_FORMAT), static_cast<unsigned int>(value));
      return percent;
    }
#endif
    return std::to_string(value);
  }
  return "";
}
