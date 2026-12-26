#pragma once

#include <BoardConfig.h>

// Puts the device to sleep: light and Bluetooth off, plugin events, sleep screen, Sync On Sleep, then
// deep sleep. Does not return: a wake is a chip reset. Main loop only.
void enterDeepSleep(bool fromTimeout = false);

// True once enterDeepSleep() has begun. A silent restart must not run then.
bool isDeepSleepStarted();

// Loads the frame a Quick Resume sleep left on the card into the framebuffer and removes the file.
// False if there is none or it cannot be read in full.
bool loadSleepFrameBuffer();

#if FREEINK_DEVICE_PAPERS3
// The side button cuts power for an instant instead of reaching a GPIO, so a click while running looks like
// a cold boot. A flash record of the running session tells the two apart.
// Called on every loop; writes only when the state changes.
void noteSessionRunning();
// At boot, once the display works: when the last session was cut off by a click, shows the sleep screen and
// powers off.
void sleepIfClickedWhileRunning();
#endif
