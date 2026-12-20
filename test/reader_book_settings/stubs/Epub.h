#pragma once

#include <Print.h>

#include <string>
#include <vector>

// What ReaderBookSettings asks of a book: its cache folder, language tag, page direction and text.
class Epub {
 public:
  struct SpineItem {
    std::string href;
  };
  std::string cachePath = "/cache";
  std::string language;
  bool rightToLeft = false;
  std::vector<std::string> chapters;
  mutable int itemsRead = 0;

  const std::string& getCachePath() const { return cachePath; }
  const std::string& getLanguage() const { return language; }
  bool pageProgressionRtl() const { return rightToLeft; }
  int getSpineItemsCount() const { return static_cast<int>(chapters.size()); }
  SpineItem getSpineItem(const int index) const { return {std::to_string(index)}; }
  bool readItemContentsToStream(const std::string& href, Print& out, size_t, bool) const {
    ++itemsRead;
    const std::string& text = chapters[std::stoi(href)];
    out.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    return true;
  }
};
