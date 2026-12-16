#include "FrontlightPanelActivity.h"

#include <BlePageTurner.h>
#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/icons/customListIcons.h"
#include "components/icons/listIcons.h"
#include "components/icons/panelIcons.h"
#include "components/icons/settingsTablerIcons.h"
#include "fontIds.h"
#include "util/NightLight.h"
#include "util/SlideSwitch.h"

namespace fui = freeink::ui;

namespace {
constexpr fui::ActionId ACTION_BRIGHTNESS = 1;
constexpr fui::ActionId ACTION_WARMTH = 2;
constexpr fui::ActionId ACTION_TOGGLE = 3;
constexpr fui::ActionId ACTION_BRIGHTNESS_STEP = 4;
constexpr fui::ActionId ACTION_WARMTH_STEP = 5;

// iOS-style geometry. The panel is a card hanging from the top of the screen:
// full-width slider pills, then a row of quick buttons. The chrome
// itself is fui::sheet / fui::sliderRow / fui::tileGrid; these constants only
// size the bands, and computePanelBottom() mirrors them.
constexpr int16_t kPanelSideMargin = 16;
constexpr int16_t kSliderRowHeight = 48;  // the pill itself (finger-sized)
constexpr int16_t kRowIconSize = 32;      // leading icon naming each slider
constexpr int16_t kRowIconBlank = 3;      // blank columns at the icon's left, so its ink starts at the margin
// Quick-setting button: a finger-sized rounded square.
constexpr int16_t kQuickCircle = 48;
constexpr int16_t kQuickIcon = 32;
constexpr int16_t kQuickCornerRadius = 12;
// Spacing on an 8 px grid: one gap between rows, controls and the edges around them.
constexpr int16_t kGap = 16;
constexpr int16_t kBatteryGap = 8;                    // below the battery line
constexpr int16_t kTopInset = 16;                     // above the battery line
constexpr int16_t kRowLeading = kRowIconSize + kGap;  // slider icon column
constexpr int16_t kQuickRowGap = 32;                  // sets the quick buttons apart from the sliders
// One percent per press, on the -/+ buttons and on the physical Left/Right keys
// alike (both repeat while held), so a level can be set exactly.
constexpr int BRIGHTNESS_STEP = 1;
// The dimmest setting is 1%, not 0: turning the light off is what the lamp
// button next to the slider is for, so a 0% "on" level would only be a second,
// worse way to reach the same place.
constexpr uint8_t MIN_BRIGHTNESS = 1;

uint8_t percentFromPermille(const int16_t permille) {
  int value = (static_cast<int>(permille) * 100 + 500) / 1000;
  if (value < 0) value = 0;
  if (value > 100) value = 100;
  return static_cast<uint8_t>(value);
}
}  // namespace

FrontlightPanelActivity::FrontlightPanelActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("FrontlightPanel", renderer, mappedInput), UiAppHost(renderer) {}

void FrontlightPanelActivity::onEnter() {
  Activity::onEnter();

  // A stored 0% predates the 1% floor (or came from the web settings): show it
  // as the floor rather than a level the slider can no longer produce. onExit
  // persists that, which is the intent — 0 is not a brightness any more.
  brightness = std::max(MIN_BRIGHTNESS, Frontlight.brightness());
  warmth = Frontlight.warmth();
  lightOn = Frontlight.isOn();
  lightOnChanged = false;
  levelsChanged = Frontlight.brightness() < MIN_BRIGHTNESS;
  editingNightLevels = nightlight::nightActive();
  nightlight::holdLevels(true);

  // Seed the touch tile's restore mode from the live setting, so toggling off
  // and back on within this session returns to the mode the user had.
  if (SETTINGS.touchReaderControls != CrossPointSettings::TOUCH_READER_OFF) {
    touchModeRestore = SETTINGS.touchReaderControls;
  }

  resetUi();
  app.on(ACTION_BRIGHTNESS, &FrontlightPanelActivity::onBrightnessEvent, this);
  app.on(ACTION_WARMTH, &FrontlightPanelActivity::onWarmthEvent, this);
  app.on(ACTION_TOGGLE, &FrontlightPanelActivity::onToggleEvent, this);
  app.on(ACTION_BRIGHTNESS_STEP, &FrontlightPanelActivity::onBrightnessStepEvent, this);
  app.on(ACTION_WARMTH_STEP, &FrontlightPanelActivity::onWarmthStepEvent, this);
  app.setScreen(&FrontlightPanelActivity::panelScreen, this);
  requestUpdate();
}

void FrontlightPanelActivity::persistLightSettings() {
  // Both are gated on the user having touched them this session (see the declarations):
  // the levels go to the night or the daytime pair, whichever the light is showing now.
  const bool lightOnSaved = lightOnChanged && SETTINGS.frontlightOn != (lightOn ? 1 : 0);
  if (!levelsChanged && !lightOnSaved) return;
  if (levelsChanged) nightlight::saveLevels(brightness, warmth, editingNightLevels);
  if (lightOnSaved) SETTINGS.frontlightOn = lightOn ? 1 : 0;
  SETTINGS.saveToFile();
}

void FrontlightPanelActivity::onExit() {
  persistLightSettings();
  nightlight::holdLevels(false);
  Activity::onExit();
}

void FrontlightPanelActivity::onBrightnessEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<FrontlightPanelActivity*>(user);
  if (event.dragPermille < 0) return;
  self->brightness = std::max(MIN_BRIGHTNESS, percentFromPermille(event.dragPermille));
  self->levelsChanged = true;
  Frontlight.setBrightness(self->brightness);
  if (!self->lightOn && !slideSwitchOwnsLight()) {
    self->lightOn = true;
    self->lightOnChanged = true;
    Frontlight.setOn(true);
  }
}

void FrontlightPanelActivity::onWarmthEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<FrontlightPanelActivity*>(user);
  if (event.dragPermille < 0) return;
  self->warmth = percentFromPermille(event.dragPermille);
  self->levelsChanged = true;
  Frontlight.setWarmth(self->warmth);
}

void FrontlightPanelActivity::onToggleEvent(const fui::ActionEvent&, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->toggleLight();
}

void FrontlightPanelActivity::onBrightnessStepEvent(const fui::ActionEvent& event, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->adjustBrightness(event.value);
}

void FrontlightPanelActivity::onWarmthStepEvent(const fui::ActionEvent& event, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->adjustWarmth(event.value);
}

void FrontlightPanelActivity::runTile(const int idx) {
  switch (idx) {
    case 0:  // Night mode (inverted output polarity, applied to the whole UI)
      SETTINGS.screenInverted = SETTINGS.screenInverted ? 0 : 1;
      SETTINGS.saveToFile();
      // Inversion rewrites every pixel; take the clean waveform so the panel
      // does not keep a ghost of the old polarity.
      cleanRefreshPending = true;
      requestUpdate();
      break;
    case 1:  // Ghost-cleanup refresh of the whole frame
      // Refreshing with the panel still up would clean a frame the user is
      // about to dismiss anyway: drop the panel first and let the repaint of
      // the screen underneath carry the clean waveform instead.
      renderer.promoteNextRefresh(HalDisplay::FULL_REFRESH);
      close();
      break;
    case 2: {  // Cycle the reading orientation
      // Ignore a repeat of the same gesture. Every step here changes the reader's viewport, and
      // the reader reflows on any change -- a full chapter repagination, seconds to tens of
      // seconds on a long chapter. So a tile that fires three times for one hold does not just
      // overshoot the orientation, it rebuilds the chapter three times, which is what #209
      // reports as "flip, indexing, flip, indexing, flip, indexing" for a single shortcut.
      const uint32_t now = millis();
      if (lastOrientationTileMs != 0 && now - lastOrientationTileMs < kOrientationTileDebounceMs) {
        LOG_INF("FLP", "Ignoring repeated orientation tile within %ums", now - lastOrientationTileMs);
        break;
      }
      lastOrientationTileMs = now;
      SETTINGS.orientation = static_cast<uint8_t>((SETTINGS.orientation + 1) % 4);
      SETTINGS.saveToFile();
      // Only the setting changes: turning the renderer cropped the portrait-only
      // screens the panel opens over. The reader reflows on its next loop().
      requestUpdate();
      break;
    }
    case 3:  // Touch reader controls (for reading with the palm on the glass)
      // Toggles the existing Settings -> Controls option, nothing lower-level:
      // that setting only governs the reader's tap/swipe handling, so the
      // panel's own gestures (including the swipe that reopens it) keep
      // working while it is off. Off remembers the mode (Tap/Swipe/Inverted
      // Tap) so toggling back does not stomp the user's choice.
      if (SETTINGS.touchReaderControls != CrossPointSettings::TOUCH_READER_OFF) {
        touchModeRestore = SETTINGS.touchReaderControls;
        SETTINGS.touchReaderControls = CrossPointSettings::TOUCH_READER_OFF;
      } else {
        SETTINGS.touchReaderControls = touchModeRestore;
      }
      SETTINGS.saveToFile();
      requestUpdate();
      break;
    case kQuickBluetooth:  // Bluetooth page turner
      if (!bleturner::status().compiledIn) break;
      SETTINGS.ble.enabled = SETTINGS.ble.enabled ? 0 : 1;
      // The panel suspends the radio; tick() reconnects in an eligible screen.
      if (!SETTINGS.ble.enabled) bleturner::switchOff();
      SETTINGS.saveToFile();
      requestUpdate();
      break;
    default:
      break;
  }
}

int FrontlightPanelActivity::quickCount() { return bleturner::status().compiledIn ? kQuickMax : kQuickMax - 1; }

void FrontlightPanelActivity::adjustBrightness(const int delta) {
  int next = static_cast<int>(brightness) + delta;
  if (next < MIN_BRIGHTNESS) next = MIN_BRIGHTNESS;
  if (next > 100) next = 100;
  if (next == brightness) return;
  brightness = static_cast<uint8_t>(next);
  levelsChanged = true;
  Frontlight.setBrightness(brightness);
  if (!lightOn && !slideSwitchOwnsLight()) {
    lightOn = true;
    lightOnChanged = true;
    Frontlight.setOn(true);
  }
  requestUpdate();
}

void FrontlightPanelActivity::adjustWarmth(const int delta) {
  int next = static_cast<int>(warmth) + delta;
  if (next < 0) next = 0;
  if (next > 100) next = 100;
  if (next == warmth) return;
  warmth = static_cast<uint8_t>(next);
  levelsChanged = true;
  Frontlight.setWarmth(warmth);
  requestUpdate();
}

void FrontlightPanelActivity::toggleLight() {
  if (slideSwitchOwnsLight()) return;  // the slide switch turns the light on and off
  lightOn = !lightOn;
  lightOnChanged = true;
  Frontlight.setOn(lightOn);
  requestUpdate();
}

void FrontlightPanelActivity::close() { finish(); }

bool FrontlightPanelActivity::handleHomeGesture() {
  close();
  return true;
}

void FrontlightPanelActivity::loop() {
  const auto touch = routeTouch(mappedInput, false, /*routeHeld=*/true);
  if (touch.routed) {
    if (app.invalidated()) requestUpdate();
    if (touch) {
      if (touch.event.dragPermille >= 0) draggingSlider = true;
      return;
    }
    // Swipe up dismisses the sheet, the way it was pulled down from the top
    // edge. draggingSlider keeps a fast slider flick from closing it.
    if (!draggingSlider && mappedInput.wasSwipe() == MappedInputManager::SwipeDir::Up) {
      close();
      return;
    }
    // panelBottom > 0 guards the frame the sheet opens in: the release that
    // opened it (a status-bar tap) is still in the input snapshot when the panel
    // runs its first loop(), and panelBottom is only known once render() has
    // measured the layout — so at 0 that release read as "tapped below the
    // sheet" and closed it again before it was ever drawn.
    if (touch.snap.touchReleased && !draggingSlider) {
      const int button = quickButtonAt(touch.snap.touchX, touch.snap.touchY);
      if (button >= 0) {
        runQuickButton(button);
        return;
      }
    }
    if (touch.snap.touchReleased && !draggingSlider && panelBottom > 0 && touch.snap.touchY >= panelBottom) {
      close();
      return;
    }
  }
  if (draggingSlider) {
    if (!touch.snap.touchHeld) {
      draggingSlider = false;
      cleanRefreshPending = true;
      requestUpdate();
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back) || mappedInput.wasLightPanelGesture()) {
    close();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (!slideSwitchOwnsLight()) toggleLight();
    return;
  }

  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenLeft},
                                       [this] { adjustBrightness(-BRIGHTNESS_STEP); });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenRight},
                                       [this] { adjustBrightness(BRIGHTNESS_STEP); });

  const int upDelta = gpio.hasEdgeSideButtons() ? -BRIGHTNESS_STEP : BRIGHTNESS_STEP;
  const int downDelta = gpio.hasEdgeSideButtons() ? BRIGHTNESS_STEP : -BRIGHTNESS_STEP;
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::ScreenUp, MappedInputManager::Button::PageBack},
                                       [this, upDelta] { adjustBrightness(upDelta); });
  buttonNavigator.onPressAndContinuous(
      {MappedInputManager::Button::ScreenDown, MappedInputManager::Button::PageForward},
      [this, downDelta] { adjustBrightness(downDelta); });
}

int FrontlightPanelActivity::computePanelBottom() const {
  const auto tokens = uiThemeTokens(uiTarget);
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int16_t lineHeight = uiTarget.lineHeight(tokens.smallText.font);
  // Slim battery band + the air around it (mirrors buildPanelScreen).
  const int y0 = std::max<int>(metrics.batteryHeight, lineHeight);
  int y = kTopInset + y0 + kBatteryGap;
  int rows = 0;
  if (Frontlight.present()) {
    rows += Frontlight.hasColorTemperature() ? 2 : 1;
    y += rows * kSliderRowHeight;
  }
  // The quick buttons are touch targets, so a buttons-only board gets none and the sheet is
  // exactly the frontlight controls. Mirrors the band buildPanelScreen() reserves.
  if (mappedInput.hasTouch()) {
    // cppcheck-suppress knownConditionTrueFalse ; rows is 0 on boards without a frontlight
    y += kQuickCircle + (rows > 0 ? kQuickRowGap - kGap : 0);
    ++rows;
  }
  // One gap between rows; the last row gets the wider kQuickRowGap below it.
  y += rows * kGap + (kQuickRowGap - kGap);
  return y;
}

void FrontlightPanelActivity::panelScreen(UiScreen& screen, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->buildPanelScreen(screen);
}

void FrontlightPanelActivity::addSliderRow(UiScreen& screen, const uint8_t* icon, const uint8_t value,
                                           const fui::ActionId sliderAction, const fui::ActionId stepAction,
                                           const bool showToggle) {
  const auto& theme = screen.theme();

  // rowProps is a member (fui::SliderRowProps embeds a 324-byte StyleSet, well past the 256-byte
  // budget a local gets -- AGENTS.md). Every field that varies between the two rows is
  // reassigned here; the rest keep their constructed defaults.
  //
  // No caption line: the leading icon says which slider this is, so a "Brightness 100%" heading
  // above it is a second label for the same control. Screen::sliderRow() would overwrite
  // captionGap with the theme's spacing, so the row is themed and placed here and handed to the
  // component directly -- which also leaves room at the left for the icon.
  rowProps.label = nullptr;
  rowProps.decrementIcon = fui::bitmapFromIcon(icon_tabler_minus_20);
  rowProps.incrementIcon = fui::bitmapFromIcon(icon_tabler_plus_20);
  rowProps.value = nullptr;
  rowProps.sliderValue = value;
  rowProps.sliderAction = sliderAction;
  rowProps.decrement = stepAction;
  rowProps.increment = stepAction;
  rowProps.decrementValue = -BRIGHTNESS_STEP;
  rowProps.incrementValue = BRIGHTNESS_STEP;
  rowProps.labelText = theme.smallText;
  rowProps.buttonText = theme.titleText;
  rowProps.buttonText.bold = true;
  rowProps.gap = kGap;
  // Rounded-square step buttons and a full stadium capsule, whatever the theme's corner radius: at this
  // height Lyra's 6 and Classic's 0 turn both into squared-off bars. Half the band height,
  // because 255 is RADIUS_INHERIT -- asking for it hands the shape back to the theme.
  rowProps.buttonRadius = static_cast<uint8_t>(kQuickCornerRadius);
  rowProps.capsuleRadius = static_cast<uint8_t>(kSliderRowHeight / 2);
  // Cancels the caption line sliderRow() reserves whether or not there is a label to put in it.
  rowProps.captionGap = static_cast<int16_t>(-screen.target().lineHeight(rowProps.labelText.font));
  if (showToggle) {
    // Lamp on/off after the +: the sliders set the level, this kills the light
    // outright. Filled glyph = on, outline = off.
    rowProps.toggleAction = ACTION_TOGGLE;
    rowProps.toggleIcon = fui::bitmapFromIcon(lightOn ? icon_sun_filled_32 : icon_sun_32);
  } else {
    rowProps.toggleAction = fui::NO_ACTION;
    rowProps.toggleIcon = fui::BitmapRef{};
  }

  fui::Rect band = screen.takeTop(fui::sliderRowHeight(screen.target(), rowProps, kSliderRowHeight), 0);
  renderer.drawIcon(icon, band.x - kRowIconBlank, band.y + (band.height - kRowIconSize) / 2, kRowIconSize);
  band.x = static_cast<int16_t>(band.x + kRowLeading);
  band.width = static_cast<int16_t>(band.width - kRowLeading);
  fui::sliderRow(screen.frame(), band, rowProps);
  screen.spacer(kGap);
}

void FrontlightPanelActivity::buildPanelScreen(UiScreen& screen) {
  const auto& theme = screen.theme();

  // Sheet chrome first: the card body and the 2px rule along its bottom edge. Screen::sheet() also
  // clamps the content area to the sheet, so every band below lays out inside
  // it. (No header: the panel is a floating card.)
  fui::SheetProps sheetProps;
  // No grabber: just air between the last row and the bottom rule.
  sheetProps.grabberWidth = 0;
  sheetProps.grabberHeight = 0;
  sheetProps.grabberMargin = 0;
  sheetProps.grabberInset = theme.spaceLg;
  screen.sheet(sheetProps, static_cast<int16_t>(panelBottom));
  screen.insetContent(fui::Insets{0, kPanelSideMargin, 0, kPanelSideMargin});

  // Reuse the exact battery renderer and header rectangle used by Home. Call
  // the base implementation directly because RoundedRaff suppresses its
  // untitled Home header.
  {
    const auto& metrics = UITheme::getInstance().getMetrics();
    screen.spacer(kTopInset);
    const int16_t bandH = std::max<int16_t>(static_cast<int16_t>(metrics.batteryHeight),
                                            screen.target().lineHeight(theme.smallText.font));
    screen.takeTop(bandH, kBatteryGap);
    // Home's header sits 8 px from the top; this panel's top inset is wider, so move it down to match.
    const int headerY = metrics.topPadding + kTopInset - 8;
    UITheme::getInstance().getTheme().BaseTheme::drawHeader(
        renderer, Rect{0, headerY, renderer.getScreenWidth(), metrics.homeTopPadding - metrics.topPadding}, nullptr);
  }

  if (Frontlight.present()) {
    // No lamp button on the row: the light switch is one of the quick buttons below, so the
    // panel has a single place that turns it on and off.
    addSliderRow(screen, PanelBrightnessIcon, brightness, ACTION_BRIGHTNESS, ACTION_BRIGHTNESS_STEP,
                 /*showToggle=*/!mappedInput.hasTouch() && !slideSwitchOwnsLight());
    if (Frontlight.hasColorTemperature()) {
      addSliderRow(screen, PanelWarmthIcon, warmth, ACTION_WARMTH, ACTION_WARMTH_STEP, /*showToggle=*/false);
    }
  }

  // Quick-setting buttons. Reserve the band here; the buttons draw as chrome in
  // render(), where the renderer's icon and circle primitives are to hand. Touch boards only --
  // they are touch targets.
  quickRowRect = fui::Rect{};
  if (mappedInput.hasTouch()) {
    // The slider rows end with one kGap already.
    if (Frontlight.present()) screen.spacer(kQuickRowGap - kGap);
    quickRowRect = screen.takeTop(kQuickCircle, 0);
  }
}

namespace {
// An orientation as the reader toolbar draws it: a tall or wide page, with a bar along the edge
// that is its top. The Rotate button shows the current one, as every button shows its state.
void drawOrientationPicture(const GfxRenderer& renderer, const int orientation, const int cx, const int cy) {
  const bool landscape = orientation % 2 == 1;
  const bool turned = orientation >= 2;
  const int w = landscape ? 30 : 22;
  const int h = landscape ? 22 : 30;
  const int x = cx - w / 2;
  const int y = cy - h / 2;
  renderer.drawRoundedRect(x, y, w, h, /*lineWidth=*/2, /*cornerRadius=*/3, true);
  renderer.fillRect(x + 5, turned ? y + h - 8 : y + 5, w - 10, 3);
}
}  // namespace

void FrontlightPanelActivity::drawQuickRow() {
  if (quickRowRect.width <= 0) return;
  const bool touchOn = SETTINGS.touchReaderControls != CrossPointSettings::TOUCH_READER_OFF;
  // A button whose setting is on is filled black, as on CrossPoint. A toggle's icon shows its
  // current state, e.g. Bluetooth off when it is off.
  const bool darkOn = SETTINGS.screenInverted != 0;
  const bool bluetoothOn = SETTINGS.ble.enabled != 0;
  const uint8_t* icons[kQuickMax] = {darkOn ? PanelMoonIcon : PanelSunIcon,
                                     PanelRefreshIcon,
                                     nullptr,  // the orientation picture, drawn below
                                     touchOn ? PanelTouchOnIcon : PanelTouchOffIcon,
                                     lightOn ? PanelBulbIcon : PanelBulbOffIcon,
                                     bluetoothOn ? PanelBluetoothIcon : PanelBluetoothOffIcon};
  const bool active[kQuickMax] = {darkOn, false, false, touchOn, lightOn, bluetoothOn};
  const int count = quickCount();

  // First and last buttons line up with the row edges; the rest share the space between.
  const int step = count > 1 ? (quickRowRect.width - kQuickCircle) / (count - 1) : 0;
  for (int i = 0; i < count; ++i) {
    const int bx = quickRowRect.x + i * step;
    const int cx = bx + kQuickCircle / 2;
    const int iconX = cx - kQuickIcon / 2;
    const int iconY = quickRowRect.y + (kQuickCircle - kQuickIcon) / 2;
    if (active[i]) {
      renderer.fillRoundedRect(bx, quickRowRect.y, kQuickCircle, kQuickCircle, kQuickCornerRadius, Color::Black);
      // drawIcon only draws ink: draw it on a white square, then invert that square.
      renderer.invertRect(iconX, iconY, kQuickIcon, kQuickIcon);
      renderer.drawIcon(icons[i], iconX, iconY, kQuickIcon);
      renderer.invertRect(iconX, iconY, kQuickIcon, kQuickIcon);
      continue;
    }
    renderer.drawRoundedRect(bx, quickRowRect.y, kQuickCircle, kQuickCircle, /*lineWidth=*/2, kQuickCornerRadius, true);
    if (icons[i]) {
      renderer.drawIcon(icons[i], iconX, iconY, kQuickIcon);
    } else {
      drawOrientationPicture(renderer, SETTINGS.orientation, cx, quickRowRect.y + kQuickCircle / 2);
    }
  }
}

int FrontlightPanelActivity::quickButtonAt(const int x, const int y) const {
  if (quickRowRect.width <= 0) return -1;
  if (y < quickRowRect.y || y >= quickRowRect.y + quickRowRect.height) return -1;
  const int count = quickCount();
  const int step = count > 1 ? (quickRowRect.width - kQuickCircle) / (count - 1) : quickRowRect.width;
  if (step <= 0 || x < quickRowRect.x) return -1;
  // Each button owns the band from halfway to its left neighbour to halfway to its right one.
  const int idx = (x - quickRowRect.x - kQuickCircle / 2 + step / 2) / step;
  return idx >= 0 && idx < count ? idx : -1;
}

void FrontlightPanelActivity::runQuickButton(const int idx) {
  if (idx == kQuickLight) {
    toggleLight();
    return;
  }
  runTile(idx);
}

void FrontlightPanelActivity::render(RenderLock&&) {
  panelBottom = computePanelBottom();

  // fui::sheet draws the card body and its bottom rule during
  // renderUi(); the battery band at the card's top is part of the screen build.
  renderUi();
  drawQuickRow();

  // A tile that rewrote the whole frame (night mode) re-drives every pixel
  // once; ordinary repaints stay on the fast path. HALF: strong enough to
  // flip the whole frame's polarity without the FULL waveform's blackout
  // flash. Any faint residue clears with the panel's dedicated refresh tile
  // or the next scheduled clean refresh.
  renderer.displayBuffer(cleanRefreshPending ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  cleanRefreshPending = false;
}
