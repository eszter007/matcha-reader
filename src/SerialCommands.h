#pragma once

// Runs one waiting CMD: line from the serial port. SCREENSHOT works in every build, the commands that
// drive a test from the host (scripts/devctl.py) need LOG_LEVEL 2.
void handleSerialCommand();

// Debug hook: poll WiFi connection state and start the web server once
// joined, then pump handleClient() every loop tick.
void pollDebugWebServer();

// True while that hook joins WiFi or runs the web server: the device must stay awake.
bool isDebugWebServerActive();
