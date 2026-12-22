#pragma once

#include "util/BookProgress.h"

struct BookmarkUtil {
  static std::string getBookmarkPath(const std::string& path) { return "/.crosspoint/marks" + flatName(path); }
};
