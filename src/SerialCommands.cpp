#include "SerialCommands.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <WiFi.h>

#include <memory>
#include <string>

#include "DeviceShortcuts.h"
#include "Globals.h"
#include "activities/ActivityManager.h"
#include "network/CrossPointWebServer.h"
#include "util/Gray16Tuning.h"
#include "util/TaskWatchdog.h"

namespace {

// Debug hook: CMD:WIFI:<ssid>:<password> over serial joins WiFi and starts
// the web server directly, bypassing on-device button navigation. Useful for
// exercising the web server (e.g. reproducing network-related bugs) without
// physical access to the device.
bool debugWifiConnecting = false;
unsigned long debugWifiStartedAt = 0;
// A join that has not finished by then is a bad network or credentials; the
// hook gives up so the device can return to its normal sleep behavior.
constexpr unsigned long kWifiDebugConnectTimeoutMs = 30000;
std::unique_ptr<CrossPointWebServer> debugWebServer;

#if LOG_LEVEL >= 2
// TAP:<x>,<y> taps the screen at logical (screenshot) coordinates; TOUCHHOLD:<x>,<y>,<ms>
// keeps the finger down that long (500 ms or more is a long press).
void injectTouchFromCommand(const String& cmd) {
  const bool hold = cmd.startsWith("TOUCHHOLD:");
  const String args = cmd.substring(hold ? 10 : 4);
  const int c1 = args.indexOf(',');
  const int c2 = c1 >= 0 ? args.indexOf(',', c1 + 1) : -1;
  const long x = c1 >= 0 ? args.substring(0, c1).toInt() : -1;
  const long y = c1 >= 0 ? args.substring(c1 + 1, c2 >= 0 ? c2 : args.length()).toInt() : -1;
  const long holdMs = hold && c2 >= 0 ? args.substring(c2 + 1).toInt() : 0;
  if (!gpio.hasTouch() || x < 0 || y < 0 || x >= renderer.getScreenWidth() || y >= renderer.getScreenHeight() ||
      holdMs < 0 || holdMs > 10000) {
    LOG_ERR("CMD", "touch %s ignored: no touch panel or bad coordinates", args.c_str());
  } else {
    float nx = 0.0f;
    float ny = 0.0f;
    renderer.logicalToTap(static_cast<int>(x), static_cast<int>(y), nx, ny);
    if (gpio.injectTouch(nx, ny, static_cast<uint16_t>(holdMs))) {
      LOG_INF("CMD", "%s %ld,%ld %ld ms", hold ? "touchhold" : "tap", x, y, holdMs);
    } else {
      LOG_ERR("CMD", "touch %ld,%ld dropped: another touch is still down", x, y);
    }
  }
}

// PRESS:<BTN> is a tap; HOLD:<BTN>:<ms> keeps the button down that long (long presses,
// key repeat). Hardware button index, not the logical (remappable) one.
void injectPressFromCommand(const String& cmd) {
  static constexpr const char* kNames[] = {"BACK", "CONFIRM", "LEFT", "RIGHT", "UP", "DOWN", "POWER"};
  static constexpr long kMaxHoldMs = 10000;
  const bool hold = cmd.startsWith("HOLD:");
  String name = cmd.substring(hold ? 5 : 6);
  long holdMs = 0;
  if (hold) {
    const int sep = name.indexOf(':');
    holdMs = sep >= 0 ? name.substring(sep + 1).toInt() : 0;
    if (sep >= 0) name = name.substring(0, sep);
    if (holdMs <= 0 || holdMs > kMaxHoldMs) {
      LOG_ERR("CMD", "hold %s: duration must be 1..%ld ms", name.c_str(), kMaxHoldMs);
      name = "";
    }
  }
  for (uint8_t i = 0; i < 7; i++) {
    if (name == kNames[i]) {
      if (gpio.injectPress(i, static_cast<uint16_t>(holdMs))) {
        LOG_INF("CMD", "%s %s %ld ms", hold ? "hold" : "press", kNames[i], holdMs);
      } else {
        LOG_ERR("CMD", "%s %s dropped: queue full", hold ? "hold" : "press", kNames[i]);
      }
    }
  }
}

void startDebugWifi(const String& cmd) {
  const String rest = cmd.substring(5);
  const int sep = rest.indexOf(':');
  if (sep < 0) {
    LOG_ERR("DEBUGHOOK", "Usage: CMD:WIFI:<ssid>:<password>");
  } else {
    const String ssid = rest.substring(0, sep);
    const String password = rest.substring(sep + 1);
    LOG_INF("DEBUGHOOK", "Connecting to WiFi SSID '%s'", ssid.c_str());
    powerManager.setPowerSaving(false);  // avoid WiFi init during clock-scaled low-power mode
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), password.c_str());
    debugWifiConnecting = true;
    debugWifiStartedAt = millis();
  }
}

// Debug builds only: remote control for driving a test from the host (scripts/devctl.py).
void runDebugCommand(const String& cmd) {
  if (cmd.startsWith("RMDIR:")) {
    // Drop one book cache, e.g. /.crosspoint/epub_<hash>_<size>_<mtime>.
    // Exactly one directory directly under /.crosspoint/: never the root itself, ".", "..", or
    // anything nested.
    const String path = cmd.substring(6);
    const String name = path.startsWith("/.crosspoint/") ? path.substring(13) : String();
    if (name.length() > 0 && name != "." && name != ".." && name.indexOf('/') < 0) {
      LOG_INF("CMD", "rmdir %s -> %d", path.c_str(), Storage.removeDir(path.c_str()));
    } else {
      LOG_ERR("CMD", "rmdir refused (one /.crosspoint/<cache> directory only): %s", path.c_str());
    }
  } else if (cmd.startsWith("OPEN:")) {
    LOG_INF("CMD", "open %s", cmd.substring(5).c_str());
    activityManager.goToReader(std::string(cmd.substring(5).c_str()));
  } else if (cmd == "HOME") {
    LOG_INF("CMD", "home");
    activityManager.goHome();
  } else if (cmd == "MEM") {
    // The heap now, rather than at the next ten-second tick: for measuring one screen.
    const auto heap = HalMemory::getInternalHeap();
    LOG_INF("CMD", "mem free=%zu min=%zu maxAlloc=%zu", heap.freeBytes, heap.minFreeBytes, heap.largestBlockBytes);
  } else if (cmd == "CLOCKSYNC") {
    // The Power + Up action; injected presses are queued one at a time, so the combination
    // itself cannot be sent.
    LOG_INF("CMD", "clock sync");
    powerManager.setPowerSaving(false);  // as the button press would: Wi-Fi cannot start throttled
    startClockSyncFromCombo();
  } else if (cmd.startsWith("TAP:") || cmd.startsWith("TOUCHHOLD:")) {
    injectTouchFromCommand(cmd);
  } else if (cmd.startsWith("PRESS:") || cmd.startsWith("HOLD:")) {
    injectPressFromCommand(cmd);
  } else if (cmd.startsWith("WIFI:")) {
    startDebugWifi(cmd);
#if CROSSPOINT_GRAY16_TUNING
  } else {
    handleGray16Command(cmd);
#endif
  }
}
#endif

}  // namespace

void handleSerialCommand() {
  // Handle incoming serial commands,
  // nb: we use logSerial from logging to avoid deprecation warnings
  if (logSerial.available() > 0) {
    String line = logSerial.readStringUntil('\n');
    if (line.startsWith("CMD:")) {
      String cmd = line.substring(4);
      cmd.trim();
      if (cmd == "SCREENSHOT") {
        const uint32_t bufferSize = display.getBufferSize();
        logSerial.printf("SCREENSHOT_START:%d\n", bufferSize);
        uint8_t* buf = display.getFrameBuffer();
        logSerial.write(buf, bufferSize);
        logSerial.printf("SCREENSHOT_END\n");
#if LOG_LEVEL >= 2
      } else {
        runDebugCommand(cmd);
#endif
      }
    }
  }
}

void pollDebugWebServer() {
  if (debugWifiConnecting) {
    if (WiFi.status() == WL_CONNECTED) {
      debugWifiConnecting = false;
      LOG_INF("DEBUGHOOK", "WiFi connected, IP=%s", WiFi.localIP().toString().c_str());
      debugWebServer.reset(new CrossPointWebServer());
      debugWebServer->begin(renderer);
      LOG_INF("DEBUGHOOK", "Web server running: %d", debugWebServer->isRunning());
    } else if (millis() - debugWifiStartedAt > kWifiDebugConnectTimeoutMs) {
      // Invalid credentials must not hold the device awake indefinitely.
      debugWifiConnecting = false;
      WiFi.mode(WIFI_OFF);
      LOG_ERR("DEBUGHOOK", "WiFi connect timed out after %lu ms", kWifiDebugConnectTimeoutMs);
    } else {
      static unsigned long lastWifiLog = 0;
      if (millis() - lastWifiLog > 2000) {
        lastWifiLog = millis();
        LOG_DBG("DEBUGHOOK", "WiFi status: %d", WiFi.status());
      }
    }
  }
  if (debugWebServer && debugWebServer->isRunning()) {
    // Mirror CrossPointWebServerActivity::loop()'s watchdog-safe burst
    // handling so this debug hook doesn't trip the watchdog on its own.
    resetTaskWatchdogIfSubscribed();
    for (int i = 0; i < 500 && debugWebServer->isRunning(); i++) {
      debugWebServer->handleClient();
      if ((i & 0x1F) == 0x1F) resetTaskWatchdogIfSubscribed();
      if ((i & 0x3F) == 0x3F) yield();
    }
  }
}

bool isDebugWebServerActive() { return debugWifiConnecting || (debugWebServer && debugWebServer->isRunning()); }
