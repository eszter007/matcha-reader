#pragma once

#include <Arduino.h>
#include <BatteryMonitor.h>
#include <InputManager.h>
#include <Logging.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cassert>

#include "HalGPIO.h"

class HalPowerManager;
extern HalPowerManager powerManager;  // Singleton

class HalPowerManager {
  int normalFreq = 0;  // MHz
  bool isLowPower = false;
  int lowFreq = 0;  // MHz while isLowPower
  // When usbHostActive() last saw a host.
  bool hostSeen = false;
  unsigned long hostSeenMs = 0;

  mutable int _batteryCachedPercent = 0;         // Last read battery percentage (0-100)
  mutable unsigned long _batteryLastPollMs = 0;  // Timestamp of last battery read in milliseconds
  mutable bool _batteryWasCharging = false;      // Charge state the smoothed ADC percentage was built under

  // Nesting count, not a flag: the render task and a foreground section build hold a lock at the
  // same time, and whichever released first would otherwise un-throttle the other.
  //
  // Atomic rather than mutex-protected: setPowerSaving() reads it from the main loop while Lock
  // ctors/dtors run on the render and build tasks, and a plain read racing those writes is UB
  // regardless of how stale a value we are willing to tolerate. 16 bits with no clamp keeps the
  // increment and decrement exactly symmetric -- Lock is non-copyable and non-movable, so every
  // increment has exactly one matching decrement and the count cannot run away.
  std::atomic<uint16_t> lockCount{0};

  // Serializes the actual setCpuFrequencyMhz() transition and the isLowPower flag behind it.
  // Locks are taken from the render and build tasks, so two tasks can now reach the transition
  // at once; without this they could interleave a raise and a drop and leave isLowPower
  // disagreeing with the real clock.
  SemaphoreHandle_t freqMutex = nullptr;

  // A USB host seen on the USB serial within USB_HOST_HOLD_MS.
  bool usbHostActive();

 public:
#if BOARD_HAS_PSRAM
  static constexpr int LOW_POWER_FREQ = 80;  // MHz
#else
  static constexpr int LOW_POWER_FREQ = 10;  // MHz
#endif
  // The USB serial (USB-Serial-JTAG on the C3) drops bytes at 10 MHz, so while a USB host is
  // attached the low-power clock stays at this. The board then runs from USB, so the saving does
  // not matter.
  static constexpr int USB_MIN_FREQ = 80;  // MHz
  // HWCDC::isPlugged() reads false for a few ms now and then with a host attached, so a host
  // counts as gone only after this long without it.
  static constexpr unsigned long USB_HOST_HOLD_MS = 1000;      // ms
  static constexpr unsigned long IDLE_POWER_SAVING_MS = 3000;  // ms
  static constexpr unsigned long BATTERY_POLL_MS = 1500;       // ms

  void begin();

  // Control CPU frequency for power saving
  void setPowerSaving(bool enabled);

  // Setup wake up GPIO and enter deep sleep
  // Should be called inside main loop() to handle the pending lock state
  // wakeOnHeldButton: arm the wake without waiting for the power button's
  // release, so a press that is still down wakes the device straight back up
  // through the normal power-button wake path.
  // wakeNow: wake again at once, booting as a power-button wake (a press during the sleep sequence).
  void startDeepSleep(HalGPIO& gpio, bool wakeOnHeldButton = false, bool wakeNow = false) const;

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Metalio Plus fallback for when the power switch did not cut power: deep
  // sleep woken by the expander's INT (any key), or, if INT is held low, stay
  // awake at the low-power clock until the power key. setup() calls it again
  // straight away after a wake that was not the power key.
  [[noreturn]] void sleepOnExpanderKey() const;
#endif

#if FREEINK_DEVICE_PICCO
  // While USB powers the device, light-sleep instead of deep sleep (deep sleep
  // cannot observe the charger), calling onStatus whenever the charging state
  // or percentage changes. Returns true when the power button ended the hold,
  // false when USB went away or was never present.
  bool holdWhileUsbPowered(HalGPIO& gpio, void (*onStatus)(bool charging, uint16_t percent)) const;
#endif

  // Get battery percentage (range 0-100)
  uint16_t getBatteryPercentage() const;

  // One fresh reading. False when the battery cannot be read, which
  // getBatteryPercentage() reports as its last value or 0.
  bool readBatteryPercentage(uint16_t& percent) const;

  // RAII helper class to manage power saving locks
  // Usage: create an instance of Lock in a scope to disable power saving, for example when running a task that needs
  // full performance. Locks nest: power saving is re-enabled when the LAST one goes out of scope.
  class Lock {
    friend class HalPowerManager;

   public:
    explicit Lock();
    ~Lock();

    // Non-copyable and non-movable
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    Lock(Lock&&) = delete;
    Lock& operator=(Lock&&) = delete;
  };
};
