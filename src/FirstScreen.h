#pragma once

#include <cstdint>

struct SilentReboot;

// How the device is coming back to life, resolved once at boot. Both resume
// flows suppress the splash and leave the panel holding its pre-boot frame; a
// plain boot shows the splash. See setup() for the resolution.
enum class BootResume : uint8_t {
  Splash,          // cold boot, flash, panic, or plain reboot
  Silent,          // heap-defrag ESP.restart() (RTC flag; lost on power loss)
  SplashlessWake,  // wake from deep sleep with the splash suppressed by the SD flag
};

// Prepares the panel for this kind of boot, then opens the first activity: the firmware picker, the
// crash report, the target of a silent restart, the last book, or Home. The display and the fonts
// must be up.
void openFirstScreen(BootResume resume, const SilentReboot& silentReboot, bool recoveryFirmwareMode,
                     bool rebootedFromPanic);
