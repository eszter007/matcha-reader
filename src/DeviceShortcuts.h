#pragma once

// Actions that a button, a combination or the Bluetooth remote runs on any screen. Main loop only.

void toggleFrontlight();

// A full refresh of what is on screen.
void forceScreenRefresh();

// Opens Sync Clock.
void startClockSyncFromCombo();

// Power + Down and Power + Up: the actions chosen in Shortcuts.
// Returns true when a combination owns this pass.
bool pollPowerCombos(bool powerUpOn);

// Sync shortcuts from a home action or a side button, and one held back until a panel has closed.
void handleSyncActions();
