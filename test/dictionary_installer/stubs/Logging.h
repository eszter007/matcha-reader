#pragma once
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
// Set DICT_TEST_LOG=1 to see the installer's log lines.
inline void dictTestLog(const char* module, const char* format, ...) {
  if (!std::getenv("DICT_TEST_LOG")) return;
  std::fprintf(stderr, "[%s] ", module);
  va_list args;
  va_start(args, format);
  std::vfprintf(stderr, format, args);
  va_end(args);
  std::fputc('\n', stderr);
}
#define LOG_ERR(...) dictTestLog(__VA_ARGS__)
#define LOG_INF(...) dictTestLog(__VA_ARGS__)
#define LOG_DBG(...) dictTestLog(__VA_ARGS__)
