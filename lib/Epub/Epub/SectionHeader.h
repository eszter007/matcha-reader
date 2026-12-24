#pragma once

#include <HalStorage.h>
#include <Logging.h>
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
    if (saved != current) note(name, forLog(current), forLog(saved));
  }

 private:
  // Fractions are logged in thousandths. Not "%g": newlib keeps the buffers of a float conversion for the
  // task's lifetime, and this runs just before a chapter is laid out.
  template <typename T>
  static long long forLog(const T value) {
    if constexpr (std::is_floating_point_v<T>) {
      // A damaged file can hold NaN or a value no integer holds.
      return value > T(-1e6) && value < T(1e6) ? static_cast<long long>(value * 1000) : -1;
    } else {
      return static_cast<long long>(value);
    }
  }

  void note(const char* name, const long long current, const long long saved) {
    matches = false;
    const int n = snprintf(differences + length, sizeof(differences) - length, "%s %lld!=%lld ", name, current, saved);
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

enum class ReadResult : uint8_t {
  Ok,         // the next read from `file` starts after the layout values
  CardError,  // can pass, and the cache may be fine
  Unusable,   // cut short, of another version or laid out with other settings: the chapter must be built again
};

// Reads the version and checks the layout values. `accepts(version)` says which versions can be read, and
// `visitFields(check)` visits the current values. A file of at least `headerBytes` holds every read, so one that fails
// is a card error.
template <typename Accepts, typename VisitFields>
ReadResult read(HalFile& file, const char* module, const uint32_t headerBytes, uint8_t& version, const Accepts& accepts,
                const VisitFields& visitFields) {
  version = UINT8_MAX;
  if (file.size() < headerBytes) {
    LOG_ERR(module, "Cache cut short");
    return ReadResult::Unusable;
  }
  if (!serialization::readPod(file, version)) return ReadResult::CardError;
  if (!accepts(version)) {
    LOG_DBG(module, "Cache of version %u", version);
    return ReadResult::Unusable;
  }
  Check check{file};
  visitFields(check);
  if (check.readFailed) return ReadResult::CardError;
  if (!check.matches) {
    // Names the fields: a chapter that is laid out again on each open looks like an endless loop in the log.
    LOG_INF(module, "Cache of other settings: now!=saved %s", check.differences);
    return ReadResult::Unusable;
  }
  return ReadResult::Ok;
}

// Runs `load(cardFailed)`, and once more when the card failed: without its cache the chapter is built again, over the
// saved one.
template <typename Load>
bool withRetry(const Load& load) {
  bool cardFailed = false;
  if (load(cardFailed)) return true;
  return cardFailed && load(cardFailed);
}

}  // namespace section_header
