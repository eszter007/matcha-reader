#pragma once

#include <Epub/css/CssParser.h>

#include <cstdint>
#include <string>
#include <vector>

// A book of one chapter: `html`, styled by `css`. Its only images are 20x40 pixels.
class Epub {
 public:
  struct SpineItem {
    std::string href;
  };
  struct TocItem {
    int spineIndex = 0;
    std::string anchor;
  };

  std::string html;
  std::string cachePath;
  std::string language = "ja";
  CssParser* css = nullptr;

  const std::string& getLanguage() const { return language; }
  const std::string& getCachePath() const { return cachePath; }
  CssParser* getCssParser() const { return css; }
  SpineItem getSpineItem(int) const { return {"c.xhtml"}; }
  int getTocIndexForSpineIndex(int) const { return -1; }
  int getTocItemsCount() const { return 0; }
  TocItem getTocItem(int) const { return {}; }
  std::optional<CssParser::StylesheetFilter> stylesheetFilterFor(const std::string&, const std::string&) const {
    return CssParser::StylesheetFilter{};
  }

  template <typename Output>
  bool readItemContentsToStream(const std::string& path, Output& output, size_t, bool = false,
                                bool (*)(void*) = nullptr, void* = nullptr) const {
    static constexpr uint8_t PNG[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13,
                                      'I',  'H', 'D', 'R', 0,  0,  0,  20, 0, 0, 0, 40};
    if (path.ends_with(".png")) return output.write(PNG, sizeof(PNG)) == sizeof(PNG);
    return output.write(reinterpret_cast<const uint8_t*>(html.data()), html.size()) == html.size();
  }
};
