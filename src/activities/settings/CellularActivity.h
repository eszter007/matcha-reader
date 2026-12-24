#pragma once

#include <CellularModem.h>

#include "activities/UiListActivity.h"

// 4G test screen: connection, SIM slot, carrier, signal and a test download. The modem's radio is
// on only while this screen is open and the connection is switched on.
class CellularActivity final : public UiListActivity {
 public:
  explicit CellularActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  static constexpr int ITEM_COUNT = 5;

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override;

 private:
  enum class Download : uint8_t { None, Running, Done, Failed };

  int listCount() const override { return ITEM_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;
  void runDownload();

  CellularModem modem;
  uint32_t shownRevision = 0;
  Download download = Download::None;
  size_t downloadBytes = 0;
  unsigned long downloadMs = 0;

  // Row values point into these, so they must outlive the frame.
  CellularModem::Status shown_;
  char signalText_[32] = {0};
  char downloadText_[32] = {0};
  freeink::ui::ListItem rowItems_[ITEM_COUNT]{};
};
