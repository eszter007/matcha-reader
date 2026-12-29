#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>

// Characters read and the seconds they took, for a reading speed.
struct CharsRead {
  uint32_t chars = 0;
  uint32_t seconds = 0;

  // 0 until there are five minutes to measure.
  uint32_t perHour() const {
    return seconds < 5 * 60 ? 0 : static_cast<uint32_t>(static_cast<uint64_t>(chars) * 3600 / seconds);
  }
  void add(const CharsRead& more) {
    chars += more.chars;
    seconds += more.seconds;
  }

  // Digits in groups of three with a space, which reads the same in every language: "115 150".
  static void format(char* out, const size_t size, const uint32_t value) {
    if (value >= 1000000) {
      snprintf(out, size, "%u %03u %03u", static_cast<unsigned>(value / 1000000),
               static_cast<unsigned>(value / 1000 % 1000), static_cast<unsigned>(value % 1000));
    } else if (value >= 1000) {
      snprintf(out, size, "%u %03u", static_cast<unsigned>(value / 1000), static_cast<unsigned>(value % 1000));
    } else {
      snprintf(out, size, "%u", static_cast<unsigned>(value));
    }
  }
};
