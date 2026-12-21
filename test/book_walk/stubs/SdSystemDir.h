#pragma once

#include <string>

namespace sdsystem {
inline std::string path(const char* leaf) { return std::string("/.system/") + leaf; }
}  // namespace sdsystem
