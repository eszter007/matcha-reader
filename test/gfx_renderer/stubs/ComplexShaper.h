#pragma once

// These tests draw no complex script.

#include <cstddef>

struct ComplexShaper {
  static size_t releaseAll() { return 0; }
  static bool containsComplexScript(const char*) { return false; }
  static bool startsComplexScript(const unsigned char*) { return false; }
  static void beginMemo() {}
  static void endMemo() {}
};
