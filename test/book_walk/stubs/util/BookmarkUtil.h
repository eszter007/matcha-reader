#pragma once

#include <algorithm>
#include <string>

class BookmarkUtil {
 public:
  static std::string getBookmarkPath(const std::string& bookPath) {
    // As on the device: the path in one name, up to its last dot.
    std::string name = bookPath.ends_with(".matcha") ? bookPath.substr(1, bookPath.size() - 8) : bookPath.substr(1);
    std::replace(name.begin(), name.end(), '/', '_');
    if (const size_t dot = name.rfind('.'); dot != std::string::npos) name.erase(dot);
    return "/.crosspoint/bookmarks/" + name + ".json";
  }
};
