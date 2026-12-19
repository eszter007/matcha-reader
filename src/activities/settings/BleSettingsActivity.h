#pragma once

#include <BlePageTurner.h>
#include <GfxRenderer.h>

#include <string>
#include <vector>

#include "activities/UiListActivity.h"

class MappedInputManager;

// Bluetooth page turner: switch it on, scan, pair a remote, forget one, and map page/chapter buttons.
// The radio and the remote belong to lib/BlePageTurner; this screen only asks it.
class BleSettingsActivity final : public UiListActivity {
 public:
  explicit BleSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("BleSettings", renderer, mappedInput, true) {}

  void onEnter() override;
  void loop() override;

 private:
  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  enum class View { Menu, Scan, Paired, Mapping };
  View view = View::Menu;
  void onBackButton() override;
  void showView(View target);
  uint32_t signature() const;
  void refresh();
  // Button mapping reads the linked remote's button edges and stores them in its table.
  void startLearning(int index);
  void stepLearning();
  void keepLearned(uint32_t code, bool hold);
  void onRowLongPress(int index) override;
  void clearMapping(int index);

  // Written on the main loop under the render lock, read by buildScreen on the render task.
  std::vector<freeink::ui::ListItem> rows;
  std::vector<std::string> labels;
  std::string status;
  uint32_t shownSignature = 0;
  uint32_t radioVisit = 0;
  unsigned long lastPollMs = 0;
  unsigned long lastStatusRepaintMs = 0;
  bleturner::Action learnAction = bleturner::Action::None;
  char learnAddr[18]{};
  static constexpr size_t MAP_ACTION_COUNT = 16;
  char mappingValues[MAP_ACTION_COUNT][32]{};
  uint32_t learnCode = 0;     // the pressed button, kept until its release
  uint32_t learnPressMs = 0;  // when it went down (the remote's clock), to tell a hold from a tap
  uint32_t learnUpMs = 0;     // when a short press came up: a second one may follow
  bool learnReleased = false;
  unsigned long learnSinceMs = 0;
  const char* learnNote = nullptr;
  char learnPrompt[192]{};  // what to press, shown under the row being mapped
};
