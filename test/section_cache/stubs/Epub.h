#pragma once

#include <Epub/css/CssParser.h>

#include <string>
#include <vector>

// A book of one chapter: `html`, styled by `css`.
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
  std::string language = "en";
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
  bool readItemContentsToStream(const std::string&, Output& output, size_t, bool = false) const {
    return output.write(reinterpret_cast<const uint8_t*>(html.data()), html.size()) == html.size();
  }
};
