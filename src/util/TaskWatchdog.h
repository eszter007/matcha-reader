#pragma once

#include <esp_err.h>
#include <esp_task_wdt.h>

inline void resetTaskWatchdogIfSubscribed() {
  if (esp_task_wdt_status(nullptr) == ESP_OK) {
    esp_task_wdt_reset();
  }
}

// A task that stops feeding the watchdog for this long panics, which reboots the device and writes
// crash_report.txt. Long enough for a slow chapter layout or SD scan, short enough to catch a hang.
constexpr uint32_t HANG_WATCHDOG_TIMEOUT_MS = 60000;

// Sets the hang timeout and watches the calling task. The task must then feed the watchdog
// (resetTaskWatchdogIfSubscribed) at least once per HANG_WATCHDOG_TIMEOUT_MS.
inline void watchCurrentTaskForHangs() {
  const esp_task_wdt_config_t config = {
      .timeout_ms = HANG_WATCHDOG_TIMEOUT_MS,
      .idle_core_mask = 0,
      .trigger_panic = true,
  };
  esp_task_wdt_reconfigure(&config);
  if (esp_task_wdt_status(nullptr) != ESP_OK) {
    esp_task_wdt_add(nullptr);
  }
}
