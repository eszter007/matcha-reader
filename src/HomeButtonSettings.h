#pragma once

#include <I18n.h>

#include "CrossPointSettings.h"
#include "SettingInfo.h"

// One key's three gesture rows, as shown by HomeButtonSettingsActivity.
struct ButtonGestureSettings {
  StrId title;
  SettingInfo (*setting)(unsigned gesture);
};

namespace home_button {
inline constexpr StrId ACTION_LABELS[] = {
    StrId::STR_HOME_SHORTCUT,    StrId::STR_STATE_OFF,         StrId::STR_PAGE_TURN,
    StrId::STR_FORCE_REFRESH,    StrId::STR_FOOTNOTES,         StrId::STR_CONFIRM,
    StrId::STR_KOSYNC,           StrId::STR_BOOKMARK_OPTION,   StrId::STR_DICTIONARY,
    StrId::STR_READER_MENU,      StrId::STR_TOGGLE_FRONTLIGHT, StrId::STR_SAVE_CLIPPING,
    StrId::STR_SYNC_STATS_CLOCK, StrId::STR_CLOCK_SYNC,        StrId::STR_BROWSE_FILES};
static_assert(sizeof(ACTION_LABELS) / sizeof(ACTION_LABELS[0]) == static_cast<unsigned>(HomeButtonAction::Count));
inline constexpr StrId GESTURE_LABELS[] = {StrId::STR_HOME_BUTTON_TAP, StrId::STR_HOME_BUTTON_DOUBLE_TAP,
                                           StrId::STR_HOME_BUTTON_LONG_PRESS};
static_assert(sizeof(GESTURE_LABELS) / sizeof(GESTURE_LABELS[0]) == 3);
inline constexpr uint8_t CrossPointSettings::* FIELDS[] = {&CrossPointSettings::homeButtonTapAction,
                                                           &CrossPointSettings::homeButtonDoubleTapAction,
                                                           &CrossPointSettings::homeButtonLongPressAction};
inline constexpr const char* KEYS[] = {"homeButtonTapAction", "homeButtonDoubleTapAction", "homeButtonLongPressAction"};
// Off first; the rest in stored order.
inline std::vector<uint8_t> order() {
  std::vector<uint8_t> out = {static_cast<uint8_t>(HomeButtonAction::Ignore)};
  for (uint8_t v = 0; v < static_cast<uint8_t>(HomeButtonAction::Count); ++v) {
    if (v != static_cast<uint8_t>(HomeButtonAction::Ignore)) out.push_back(v);
  }
  return out;
}
inline SettingInfo setting(const unsigned gesture) {
  return SettingInfo::StaticEnum(GESTURE_LABELS[gesture], FIELDS[gesture], ACTION_LABELS, KEYS[gesture],
                                 StrId::STR_CAT_CONTROLS)
      .withEnumOrder(order());
}
inline bool isSetting(uint8_t CrossPointSettings::* field) {
  return field == FIELDS[0] || field == FIELDS[1] || field == FIELDS[2];
}
static_assert(sizeof(FIELDS) / sizeof(FIELDS[0]) == 3);
#if FREEINK_CAP_TOUCH
inline constexpr ButtonGestureSettings SCREEN{StrId::STR_HOME_BUTTON, &setting};
#endif
}  // namespace home_button

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
// The Metalio E-Ink4-Plus side shortcut key takes the same actions.
namespace shortcut_button {
inline constexpr StrId GESTURE_LABELS[] = {StrId::STR_SHORTCUT_BUTTON_PRESS, StrId::STR_SHORTCUT_BUTTON_DOUBLE_PRESS,
                                           StrId::STR_SHORTCUT_BUTTON_LONG_PRESS};
inline constexpr uint8_t CrossPointSettings::* FIELDS[] = {&CrossPointSettings::shortcutButtonTapAction,
                                                           &CrossPointSettings::shortcutButtonDoubleTapAction,
                                                           &CrossPointSettings::shortcutButtonLongPressAction};
inline constexpr const char* KEYS[] = {"shortcutButtonTapAction", "shortcutButtonDoubleTapAction",
                                       "shortcutButtonLongPressAction"};
inline bool isSetting(uint8_t CrossPointSettings::* field) {
  return field == FIELDS[0] || field == FIELDS[1] || field == FIELDS[2];
}
static_assert(sizeof(GESTURE_LABELS) / sizeof(GESTURE_LABELS[0]) == 3 && sizeof(FIELDS) / sizeof(FIELDS[0]) == 3);
inline SettingInfo setting(const unsigned gesture) {
  return SettingInfo::StaticEnum(GESTURE_LABELS[gesture], FIELDS[gesture], home_button::ACTION_LABELS, KEYS[gesture],
                                 StrId::STR_CAT_CONTROLS)
      .withEnumOrder(home_button::order());
}
inline constexpr ButtonGestureSettings SCREEN{StrId::STR_SHORTCUT_BUTTON, &setting};
}  // namespace shortcut_button
#endif
