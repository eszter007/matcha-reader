#pragma once

// Puts the device to sleep: light and Bluetooth off, plugin events, sleep screen, Sync On Sleep, then
// deep sleep. Does not return: a wake is a chip reset. Main loop only.
void enterDeepSleep(bool fromTimeout = false);

// True once enterDeepSleep() has begun. A silent restart must not run then.
bool isDeepSleepStarted();

// Loads the frame a Quick Resume sleep left on the card into the framebuffer and removes the file.
// False if there is none or it cannot be read in full.
bool loadSleepFrameBuffer();
