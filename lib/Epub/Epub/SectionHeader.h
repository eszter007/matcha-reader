#pragma once

#include <HalStorage.h>
#include <Serialization.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <type_traits>

// A section cache header starts with its version byte and the values the pages were laid out with. Each cache
// lists those values once, in file order, in a visitor that calls `visit(name, value)`. The writer, the check when
// a chapter is opened and the header size all use that list.
namespace section_header {

struct Writer {
  HalFile& file;
  template <typename T>
  void operator()(const char*, const T& value) {
    serialization::writePod(file, value);
  }
};

// Reads the values back and compares them with the current ones.
struct Check {
  HalFile& file;
  bool matches = true;
  bool readFailed = false;     // a card error: the values say nothing about the file
  char differences[160] = {};  // "name current!=saved ", for the log
  size_t length = 0;

  template <typename T>
  void operator()(const char* name, const T& current) {
    // A damaged file can hold any byte, which a bool could not.
    std::conditional_t<std::is_same_v<T, bool>, uint8_t, T> saved{};
    if (!serialization::readPod(file, saved)) readFailed = true;
    if (saved != current) note(name, static_cast<double>(current), static_cast<double>(saved));
  }

 private:
  void note(const char* name, const double current, const double saved) {
    matches = false;
    const int n =
        snprintf(differences + length, sizeof(differences) - length, "%s %.10g!=%.10g ", name, current, saved);
    if (n > 0) length = std::min(length + static_cast<size_t>(n), sizeof(differences) - 1);
  }
};

struct Size {
  uint32_t bytes = 0;
  template <typename T>
  constexpr void operator()(const char*, const T&) {
    bytes += sizeof(T);
  }
};

}  // namespace section_header
