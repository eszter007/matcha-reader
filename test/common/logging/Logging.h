#pragma once

// Host stand-in for lib/Logging/Logging.h, which needs Arduino's HardwareSerial. The arguments are
// type-checked but never evaluated, so a log line has no side effects and needs no definitions.
template <typename... Args>
void logNothing(Args...) {}

#define LOG_ERR(...) static_cast<void>(sizeof((logNothing(__VA_ARGS__), 0)))
#define LOG_INF(...) static_cast<void>(sizeof((logNothing(__VA_ARGS__), 0)))
#define LOG_DBG(...) static_cast<void>(sizeof((logNothing(__VA_ARGS__), 0)))
