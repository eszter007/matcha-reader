#pragma once

#include <string_view>

namespace FsHelpers {
// A .txt file the device writes for itself rather than a book: the crash and reset logs (HalSystem), or the
// clippings export (ClippingsManager). Home and the Library leave these out; the file browser
// still lists and opens them. The device writes them to the root of the card, so a file of the same
// name in a folder is a book. Takes a path from the root or a bare file name.
// Any letter case: FAT names are case-insensitive, and a copy can turn the name to capitals.
inline bool isDeviceTextFile(const std::string_view path) {
  const std::string_view name = path.substr(path.starts_with('/') ? 1 : 0);
  const auto equalsIgnoringCase = [name](const std::string_view lower) {
    if (name.size() != lower.size()) return false;
    for (size_t i = 0; i < name.size(); i++) {
      const char c = name[i] >= 'A' && name[i] <= 'Z' ? static_cast<char>(name[i] + ('a' - 'A')) : name[i];
      if (c != lower[i]) return false;
    }
    return true;
  };
  return equalsIgnoringCase("crash_report.txt") || equalsIgnoringCase("reset_report.txt") ||
         equalsIgnoringCase("my clippings.txt");
}
}  // namespace FsHelpers
