#pragma once

#include <Arduino.h>
#include <HalStorage.h>

#include <string>

// A book whose chapter 1 holds the notes.
class Epub {
 public:
  struct SpineItem {
    std::string href;
  };
  std::string notes;
  mutable int unpacked = 0;

  const std::string& getCachePath() const { return cachePath; }
  int resolveHrefToSpineIndex(const std::string& href) const { return href.rfind("notes.xhtml", 0) == 0 ? 1 : -1; }
  SpineItem getSpineItem(int) const { return {"notes.xhtml"}; }
  bool readItemContentsToStream(const std::string&, HalFile& out, size_t) const {
    ++unpacked;
    return out.write(notes.data(), notes.size()) == notes.size();
  }

 private:
  std::string cachePath = "/cache";
};
