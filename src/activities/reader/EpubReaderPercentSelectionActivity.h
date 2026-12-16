#pragma once

#include "MappedInputManager.h"
#include "activities/Activity.h"
#include "components/UiAppHost.h"
#include "util/ButtonNavigator.h"

class EpubReaderPercentSelectionActivity final : public Activity, private UiAppHost {
 public:
  // Whole-percent selector for jumping within a book.
  explicit EpubReaderPercentSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                              int initialPercent, bool scrubOnEnter = false);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  // Set when the reader page underneath drew images: its gray charge survives a FAST
  // diff and would show through this screen. Scrubbed once on the first paint.
  const bool scrubOnEnter_;
  bool firstPaint_ = true;
  static void percentScreen(UiScreen& screen, void* user);
  static void onKeypadEvent(const freeink::ui::ActionEvent& event, void* user);
  void buildPercentScreen(UiScreen& screen);
  void buildKeypad(UiScreen& screen);
  void handleKey(int value, bool fromTouch = false);
  void moveKeypadFocus(int row, int column);
  void cancel();
  void confirm();

  // Current percent value (0-100) shown on the slider.
  int percent = 0;

  ButtonNavigator buttonNavigator;

  bool keypadActive = false;
  bool hasTyped = false;
  int8_t keypadFocus = 0;

  void adjustPercent(int delta);
};
