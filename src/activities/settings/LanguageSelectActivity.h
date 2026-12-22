#pragma once

#include <GfxRenderer.h>
#include <I18n.h>

#include "activities/UiListActivity.h"

class MappedInputManager;

/**
 * Activity for selecting UI language
 */
class LanguageSelectActivity final : public UiListActivity {
 public:
  explicit LanguageSelectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;

 private:
  int listCount() const override { return totalItems + updateRow; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  constexpr static uint8_t totalItems = getLanguageCount();
  // 1 when the "Update language packs" row heads the list, so list index - updateRow is the
  // language row.
  uint8_t updateRow = 0;

  void downloadPack(Language target);
  void buildRows();

  // Row storage: totalItems is a compile-time constant, so a fixed-capacity
  // array avoids any heap allocation for the row list. Built in
  // onEnter() and again after a cancelled download; the labels point into the
  // current language's strings.
  freeink::ui::ListItem rowItems[totalItems + 1]{};
};
