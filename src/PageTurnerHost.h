#pragma once

#include <BlePageTurner.h>

// Bluetooth page turner (lib/BlePageTurner): what the module may ask of this firmware. The module
// owns the radio; tick() tells it what is on screen, and the screen changes and sleep ask it to stop.
// Main loop only.
namespace pageturner {

// Hands the module this host and the saved settings. Once at boot, after the settings are loaded.
void begin();

// Once per main loop pass. True when the remote acted in this pass.
bool tick();

// True once for a Sleep or Refresh the remote asked for. The main loop runs these after tick(),
// because sleep stops the radio.
bool takePending(bleturner::Action action);

// True while the radio needs the CPU at full speed.
bool holdsCpu();

}  // namespace pageturner
