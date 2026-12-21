#pragma once

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "FakeBook.h"

// A folder listing of the fake page caches.
class HalFile {
 public:
  HalFile() = default;
  explicit HalFile(std::string name) : open(true), name(std::move(name)) {}
  explicit HalFile(std::vector<std::string> entries) : open(true), directory(true), entries(std::move(entries)) {}
  explicit operator bool() const { return open; }
  bool operator!() const { return !open; }
  bool isDirectory() const { return directory; }
  HalFile openNextFile() {
    if (fake.listingCutAfter >= 0 && next >= static_cast<size_t>(fake.listingCutAfter) && next < entries.size()) {
      cut = true;
      return HalFile();
    }
    return next < entries.size() ? HalFile(entries[next++]) : HalFile();
  }
  bool listingFailed() const { return cut; }
  void getName(char* out, const size_t size) const { snprintf(out, size, "%s", name.c_str()); }

 private:
  bool open = false;
  bool directory = false;
  std::string name;
  std::vector<std::string> entries;
  size_t next = 0;
  bool cut = false;
};

struct HalStorage {
  bool exists(const char*) const { return fake.folderExists; }
  HalFile open(const char* path) const {
    fake.listings++;
    if (!fake.folderOpens) return HalFile();
    std::vector<std::string> names = fake.extraFiles;
    const bool vertical = std::string(path) == "/cache/vsections";
    for (const auto& [spine, cache] : vertical ? fake.vertical : fake.horizontal) {
      names.push_back(std::to_string(spine) + ".bin");
    }
    return HalFile(std::move(names));
  }
};

inline HalStorage Storage;
