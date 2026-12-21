#pragma once

#include <string>

#include "FakeHash.h"

class BookmarkUtil {
 public:
  static std::string getBookmarkPath(const std::string& bookPath) {
    return "/.crosspoint/bookmarks/" + fakeHashHex(bookPath).substr(0, 8) + ".json";
  }
};
